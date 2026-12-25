"""Looped ConvNeXt V2 programs (build.rb) on a Hexagon board running onnx-remote-hexagon-worker.

    python run.py images IMAGENETTE.parquet OUT.npz [--per-class 60]   # needs pyarrow and Pillow
    python run.py bench A.tghx B.tghx ... [--host H] [--port P]        # interleaved; the DSP call and the whole request
    python run.py accuracy OUT.npz A.tghx ... [--save P.npz]           # top-1 over all 1000 classes

Imagenette is ten ImageNet classes (its validation split as a parquet file: columns image, label).
"""
import argparse
import hashlib
import io
import os
import sys
import time

import numpy as np

from export import MEAN, STD

HERE = os.path.dirname(os.path.abspath(__file__))
CLASSES = [0, 217, 482, 491, 497, 566, 569, 571, 574, 701]  # Imagenette's labels as ImageNet's


def crop(data):
    """The checkpoints' preprocessing: short side 256 (bicubic), center crop 224; uint8 [3, 224, 224]."""
    from PIL import Image
    im = Image.open(io.BytesIO(data)).convert("RGB")
    s = 256 / min(im.size)
    im = im.resize([max(256, round(x * s)) for x in im.size], Image.BICUBIC)
    left, top = (round((x - 224) / 2) for x in im.size)
    return np.asarray(im.crop((left, top, left + 224, top + 224))).transpose(2, 0, 1)


def normalize(x):
    return ((x.astype(np.float32) / 255 - MEAN[:, None, None]) / STD[:, None, None]).astype(np.float32)


def images(path, out, per_class):
    import pyarrow.parquet as pq
    t = pq.read_table(path)
    labels = np.array(t["label"].to_pylist())
    pick = np.concatenate([np.flatnonzero(labels == c)[::max(1, (labels == c).sum() // per_class)][:per_class] for c in range(10)])
    x = np.stack([crop(t["image"][int(i)].as_py()["bytes"]) for i in pick])
    np.savez(out, x=x, y=np.array(CLASSES)[labels[pick]])
    print("%s: %d images" % (out, len(x)))


class Programs:
    def __init__(self, paths, host, port):
        sys.path.insert(0, os.environ.get("ONNX_REMOTE_CLIENT", os.path.join(HERE, "../../hexagon-llm/common")))
        import onnx_remote_client as C
        self.C, self.cli, self.ids, self.pixels = C, C.Client(host, port, io_timeout=60, keepalive=True), {}, {}
        for p in paths:
            with open(p, "rb") as f:
                data = f.read()
            self.ids[p] = "lcn_" + hashlib.sha1(data).hexdigest()[:12]
            self.pixels[p] = b"\ninput 0 2 " in data  # (build.rb --pixels)
            self.cli.load_compiled(self.ids[p], data)

    def run(self, path, x):
        """x: uint8 [3, 224, 224]. (logits, ms in the DSP's call, ms for the request)"""
        x = np.ascontiguousarray(x) if self.pixels[path] else normalize(x)
        t = time.perf_counter()
        r = self.cli.request("run_compiled", [x.reshape(-1)], artifact_id=self.ids[path], profiling=self.C.PROFILING_DETAILED)
        wall = (time.perf_counter() - t) * 1e3
        return np.asarray(r.outputs[0])[:1000], sum(e.duration_us for e in r.profile if e.name.startswith("call_")) / 1e3, wall


def bench(progs, seconds):
    x = np.random.default_rng(0).integers(0, 256, (3, 224, 224), np.uint8)
    ms, wall = {p: [] for p in progs.ids}, {p: [] for p in progs.ids}
    end = time.time() + seconds
    while time.time() < end:
        for p in progs.ids:
            for i in range(11):
                _, m, w = progs.run(p, x)
                if i:  # (the first after another program: cold caches)
                    ms[p].append(m)
                    wall[p].append(w)
    for p in progs.ids:
        print("%-24s DSP median %.2f ms (%.2f - %.2f), request %.2f ms" % (
            os.path.basename(p), np.median(ms[p]), *np.percentile(ms[p], [5, 95]), np.median(wall[p])))


def accuracy(progs, data, save):
    with np.load(data) as d:
        x, y = d["x"], d["y"]
    out = {p: np.stack([progs.run(p, a)[0] for a in x]) for p in progs.ids}
    for p, v in out.items():
        print("%-24s top-1 %.2f %% of %d" % (os.path.basename(p), 100 * (v.argmax(1) == y).mean(), len(y)))
    if save:
        np.savez(save, **{os.path.basename(p): v for p, v in out.items()})


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("images")
    p.add_argument("parquet")
    p.add_argument("out")
    p.add_argument("--per-class", type=int, default=60)
    for name in ("bench", "accuracy"):
        p = sub.add_parser(name)
        if name == "accuracy":
            p.add_argument("data")
            p.add_argument("--save")
        else:
            p.add_argument("--seconds", type=float, default=15)
        p.add_argument("programs", nargs="+")
        p.add_argument("--host", default="127.0.0.1")
        p.add_argument("--port", type=int, default=39520)
    a = ap.parse_args()
    if a.cmd == "images":
        return images(a.parquet, a.out, a.per_class)
    progs = Programs(a.programs, a.host, a.port)
    bench(progs, a.seconds) if a.cmd == "bench" else accuracy(progs, a.data, a.save)


if __name__ == "__main__":
    main()
