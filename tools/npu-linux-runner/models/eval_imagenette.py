"""Top-1 accuracy of ONNX classifiers on the Intel NPU, on real labeled images (Imagenette validation set).

Each model runs on the NPU as one OpenVINO-compiled blob (run_model.build, cut "whole") and on onnxruntime's CPU
provider. Per model it reports:

  top-1      argmax over all 1000 ImageNet classes equals the label
  top-1/10   argmax over the 10 Imagenette classes only equals the label
  agree      the NPU's 1000-way argmax equals onnxruntime's for the same model

Imagenette (https://github.com/fastai/imagenette) is 10 ImageNet classes; a class folder is the ImageNet synset, so
the label is that synset's ImageNet-1k index (SYNSETS below). Preprocessing: resize the shorter side to 256
(bilinear), center crop 224, ImageNet mean and std, NCHW float32. A model with a 12-channel input (made by
first_conv_s2d.py) gets the image in space-to-depth layout; one rewritten by stem_rewrite.py (unfolded, uint8 or NHWC
input) gets what its "stem_input" metadata asks for, and is compiled by bench_stem.compile_model().

Usage:
  python eval_imagenette.py --data ~/imagenette2-320/val fp32=resnet50_opset17.onnx int8=resnet50_qdq_inet.onnx \
      [--per-class 50] [--precision FP16] [--json out.json]

A model calibrated on images from --data is not a held-out result: calibrate on the train split.
"""
import argparse
import json
import os
import sys
import time

import numpy as np
import onnx

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bench_stem  # noqa: E402
import ovnpu  # noqa: E402
import run_model  # noqa: E402
import stem_rewrite  # noqa: E402

SYNSETS = {
    "n01440764": 0,    # tench
    "n02102040": 217,  # English springer
    "n02979186": 482,  # cassette player
    "n03000684": 491,  # chain saw
    "n03028079": 497,  # church
    "n03394916": 566,  # French horn
    "n03417042": 569,  # garbage truck
    "n03425413": 571,  # gas pump
    "n03445777": 574,  # golf ball
    "n03888257": 701,  # parachute
}
CLASSES = np.array(sorted(SYNSETS.values()))
MEAN = np.array([0.485, 0.456, 0.406], np.float32)
STD = np.array([0.229, 0.224, 0.225], np.float32)


def preprocess(path):
    from PIL import Image
    im = Image.open(path).convert("RGB")
    w, h = im.size
    s = 256 / min(w, h)
    im = im.resize((max(224, round(w * s)), max(224, round(h * s))), Image.BILINEAR)
    w, h = im.size
    l, t = (w - 224) // 2, (h - 224) // 2
    arr = np.asarray(im.crop((l, t, l + 224, t + 224)), np.float32) / 255.0
    return ((arr - MEAN) / STD).transpose(2, 0, 1)[None].astype(np.float32)


def images(root, per_class):
    """(path, label) pairs, sorted, at most per_class per class (0 = all)."""
    out = []
    for syn in sorted(SYNSETS):
        d = os.path.join(root, syn)
        files = sorted(f for f in os.listdir(d) if f.lower().endswith((".jpeg", ".jpg", ".png")))
        out += [(os.path.join(d, f), SYNSETS[syn]) for f in (files[:per_class] if per_class else files)]
    return out


class Counter:
    def __init__(self):
        self.n = self.top1 = self.top1_10 = self.ort_top1 = self.agree = 0
        self.max_diff = 0.0
        self.per_class = {c: [0, 0] for c in CLASSES.tolist()}

    def add(self, got, ref, label):
        self.n += 1
        g = int(got.argmax())
        self.top1 += g == label
        self.top1_10 += int(CLASSES[got[CLASSES].argmax()]) == label
        self.ort_top1 += int(ref.argmax()) == label
        self.agree += g == int(ref.argmax())
        self.max_diff = max(self.max_diff, float(np.abs(got - ref).max()))
        self.per_class[label][0] += g == label
        self.per_class[label][1] += 1

    def row(self):
        p = lambda k: 100.0 * k / max(self.n, 1)  # noqa: E731
        return {"images": self.n, "top1": p(self.top1), "top1_10": p(self.top1_10), "ort_top1": p(self.ort_top1),
                "agree": p(self.agree), "disagree": self.n - self.agree, "max_logit_diff": self.max_diff,
                "per_class_top1": {str(c): p_c[0] / max(p_c[1], 1) for c, p_c in self.per_class.items()}}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("models", nargs="+", help="NAME=MODEL.onnx")
    ap.add_argument("--data", required=True, help="Imagenette split directory (synset folders)")
    ap.add_argument("--per-class", type=int, default=0, help="images per class (0 = all)")
    ap.add_argument("--precision", choices=("FP16", "FP32"), default="FP16", help="NPU IO precision")
    ap.add_argument("--json", help="write the results here")
    args = ap.parse_args()

    import onnxruntime as ort
    dtype = np.float16 if args.precision == "FP16" else np.float32
    runs = []
    for spec in args.models:
        name, path = spec.split("=", 1)
        model = onnx.load(path)
        tags = stem_rewrite.stem_input(model)
        if set(tags) - {"s2d"}:  # stem_rewrite.py's input forms: compiled with their input precision and layout
            req = ovnpu.load(bench_stem.compile_model(path)[0]).create_infer_request()
            segs = None
        else:
            segs, req = run_model.build(model, "whole", 1, args.precision), None
        sess = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
        runs.append((name, segs, req, sess, model.graph.input[0].name, model.graph.output[0].name, tags, Counter()))
    data = images(os.path.expanduser(args.data), args.per_class)
    t0 = time.time()
    for i, (path, label) in enumerate(data, 1):
        x = preprocess(path)
        for name, segs, req, sess, iname, oname, tags, c in runs:
            x_in = stem_rewrite.prepare(tags, x)
            x_ort = stem_rewrite.prepare([t for t in tags if t != "nhwc"], x)  # the model itself is NCHW
            if segs is not None:
                got = run_model.run(segs, {iname: x_in}, [oname], "chain", dtype)[0].reshape(-1)
            else:
                req.infer({0: x_in if x_in.dtype == np.uint8 else x_in.astype(np.float16)})
                got = req.get_output_tensor(0).data.astype(np.float32).reshape(-1)
            ref = sess.run([oname], {iname: x_ort})[0].reshape(-1)
            c.add(got, ref, label)
        if i % 500 == 0 or i == len(data):
            print("%d/%d images, %.0f s" % (i, len(data), time.time() - t0), flush=True)

    results = {}
    print("%-10s %7s %8s %9s %9s %10s %14s" % ("model", "images", "top-1", "top-1/10", "ORT top-1", "agree", "max logit diff"))
    for name, *_, c in runs:
        r = results[name] = c.row()
        print("%-10s %7d %7.2f%% %8.2f%% %8.2f%% %6.2f%% (%d) %14.3f" % (
            name, r["images"], r["top1"], r["top1_10"], r["ort_top1"], r["agree"], r["disagree"], r["max_logit_diff"]))
    if args.json:
        with open(args.json, "w") as f:
            json.dump({"data": args.data, "precision": args.precision, "results": results}, f, indent=1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
