"""Looped ConvNeXt V2 on the Intel NPU through the driver alone (../zenpu.py): build, time, and top-1.

    python run.py build CHECKPOINT OUT.blob [--form plain|fp16|int8|best] [--calib DATA] [--freeze [--keep 0.0@3]]
    python run.py bench A.blob B.blob ...             # alternating rounds, so that all see the same device state
    python run.py accuracy DATA A.blob ... [--per-class 60]

Forms: plain (as PyTorch exports it), fp16 (the NPU's form), int8 (that with int8 weights), best (and the depthwise
convolutions' inputs and some others in uint8; needs --calib). --freeze changes the function: the GRNs of stages 1 and 2,
but for those of --keep, scale by constants, their means over DATA. DATA has a folder of images a class:
a number (ImageNetV2), or an ImageNet id (Imagenette, ten classes; not for --freeze). Top-1 is over all 1000.
"""
import argparse
import os
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..")]
SYNSETS = {"n01440764": 0, "n02102040": 217, "n02979186": 482, "n03000684": 491, "n03028079": 497, "n03394916": 566,
           "n03417042": 569, "n03425413": 571, "n03445777": 574, "n03888257": 701}


def preprocess(path):
    """The checkpoints' preprocessing: short side 256 (bicubic), center crop 224, ImageNet mean and std."""
    from PIL import Image
    im = Image.open(path).convert("RGB")
    w, h = im.size
    s = 256 / min(w, h)
    im = im.resize((max(256, round(w * s)), max(256, round(h * s))), Image.BICUBIC)
    left, top = round((im.size[0] - 224) / 2), round((im.size[1] - 224) / 2)
    a = np.asarray(im.crop((left, top, left + 224, top + 224)), np.float32) / 255
    a = (a - np.float32([0.485, 0.456, 0.406])) / np.float32([0.229, 0.224, 0.225])
    return a.transpose(2, 0, 1)[None]


def images(root, per_class):
    """(path, label), evenly spaced over each class's sorted files."""
    out = []
    for name in sorted(os.listdir(root)):
        label = int(name) if name.isdigit() else SYNSETS.get(name)
        if label is not None:
            files = sorted(os.listdir(os.path.join(root, name)))
            out += [(os.path.join(root, name, f), label) for f in files[::max(1, len(files) // per_class)][:per_class]]
    return out


def sample(root, n):
    """n preprocessed images, evenly spaced over the classes."""
    files = images(root, 3)
    return [preprocess(files[i][0]) for i in np.unique(np.linspace(0, len(files) - 1, n).astype(int))]


def build(checkpoint, out, form, calib, keep=None, distilled=None):
    import export
    import ov_ir
    import zenpu

    depths, repeats, w = export.load(checkpoint)
    scales = {}
    if distilled:
        w, frozen, scales = export.load_distilled(distilled)
    else:
        frozen = export.freeze(depths, repeats, w, sample(calib, 500), keep) if keep is not None else {}
    ranges = export.calibrate(depths, repeats, w, sample(calib, 30), frozen=frozen, scales=scales) if form == "best" else None
    m = export.classifier(depths, repeats, w, plain=form == "plain", int8=form in ("int8", "best"), ranges=ranges,
                          frozen=frozen, scales=scales)
    xml, weights, io = ov_ir.to_ir(m, 10, 10)  # fp16 in and out
    blob = zenpu.Device().compile(xml, weights, ov_ir.build_flags(io)).native()
    with open(out, "wb") as f:
        f.write(blob)
    print("%s: %s, passes %s, %d GRNs frozen, %.1f MB" % (out, form, repeats, len(frozen), len(blob) / 2 ** 20))


def load(paths):
    import zenpu
    dev = zenpu.Device()
    out = []
    for p in paths:
        with open(p, "rb") as f:
            out.append((os.path.basename(p), dev.graph(f.read())))
    return out


def bench(paths, seconds):
    graphs = load(paths)
    ms = {n: [] for n, _ in graphs}
    end = time.time() + seconds
    while time.time() < end:
        for n, g in graphs:
            g.run()
            t = time.perf_counter()
            for _ in range(15):
                g.run()
            ms[n].append((time.perf_counter() - t) / 15e-3)
    for n, v in ms.items():
        print("%-28s median %.2f ms (%.2f - %.2f)" % (n, np.median(v), min(v), max(v)))


def accuracy(root, paths, per_class):
    graphs, data = load(paths), images(root, per_class)
    right = {n: 0 for n, _ in graphs}
    for path, label in data:
        x = preprocess(path)
        for n, g in graphs:
            g.view("image", x.shape)[...] = x
            g.run()
            right[n] += int(g.view("logits", (-1,)).argmax()) == label
    for n, k in right.items():
        print("%-28s top-1 %.2f %% of %d" % (n, 100 * k / len(data), len(data)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("checkpoint")
    p.add_argument("out")
    p.add_argument("--form", choices=("plain", "fp16", "int8", "best"), default="best")
    p.add_argument("--calib", help="images to calibrate on (not the ones accuracy is measured on)")
    p.add_argument("--freeze", action="store_true", help="constant GRN scales in stages 1 and 2")
    p.add_argument("--keep", nargs="+", default=[], metavar="F.B@P", help="GRNs not to freeze: features.F, block B, pass P")
    p.add_argument("--distilled", metavar="NPZ", help="weights and constant norms from distil.py, for CHECKPOINT's shape")
    p = sub.add_parser("bench")
    p.add_argument("blobs", nargs="+")
    p.add_argument("--seconds", type=float, default=15)
    p = sub.add_parser("accuracy")
    p.add_argument("data")
    p.add_argument("blobs", nargs="+")
    p.add_argument("--per-class", type=int, default=60)
    a = ap.parse_args()
    if a.cmd == "build":
        if (a.form == "best" or a.freeze) and not a.calib:
            ap.error("--form best and --freeze need --calib")
        if a.distilled and (a.freeze or a.form == "plain"):
            ap.error("--distilled is not for --freeze or --form plain")
        if a.keep and not a.freeze:
            ap.error("--keep needs --freeze")
        if a.freeze and a.form == "plain":
            ap.error("--freeze is not for --form plain")
        build(a.checkpoint, a.out, a.form, a.calib, a.keep if a.freeze else None, a.distilled)
    elif a.cmd == "bench":
        bench(a.blobs, a.seconds)
    else:
        accuracy(a.data, a.blobs, a.per_class)


if __name__ == "__main__":
    main()
