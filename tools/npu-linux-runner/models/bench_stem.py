"""Throughput and latency of whole-graph models on the NPU, run alternately (rounds of each in turn), for comparing
rewrites of one network. Each model gets its input through stem_rewrite.prepare() (so s2d, unfolded and uint8-input
models take the same image), and its logits are checked against onnxruntime on the first model.

Usage:
  python bench_stem.py MODEL.onnx ... [-n 2000] [--rounds 4] [--streams 2]
"""
import argparse
import os
import subprocess
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ovnpu  # noqa: E402
import stem_rewrite  # noqa: E402


def compile_model(path):
    tags = stem_rewrite.stem_input(path)
    ip = "U8" if any(t.startswith("u8") for t in tags) else "FP16"
    layout = ["-il", "NHWC", "-iml", "NCHW"] if "nhwc" in tags else []
    blob = os.path.join(ovnpu.cache_dir(), "bench_%s_%d_%s%s.blob" % (os.path.basename(path), int(os.path.getmtime(path)), ip,
                                                                     "_nhwc" if layout else ""))
    if not os.path.exists(blob):
        tool = ovnpu.compile_tool()
        tool_dir = os.path.dirname(os.path.abspath(tool))
        env = dict(os.environ, LD_LIBRARY_PATH=tool_dir + ":" + os.environ.get("LD_LIBRARY_PATH", ""))
        r = subprocess.run([tool, "-m", os.path.abspath(path), "-d", "NPU", "-o", blob + ".tmp", "-ip", ip, "-op", "FP16"] + layout,
                           capture_output=True, text=True, cwd=tool_dir, env=env)
        if r.returncode != 0:
            raise RuntimeError((r.stderr or r.stdout)[-400:])
        os.replace(blob + ".tmp", blob)
    return blob, tags


def throughput(cm, x, n, streams):
    import openvino as ov
    q = ov.AsyncInferQueue(cm, streams)
    q.set_callback(lambda req, i: None)
    for _ in range(4 * streams):
        q.start_async({0: x})
    q.wait_all()
    t = time.perf_counter()
    for _ in range(n):
        q.start_async({0: x})
    q.wait_all()
    return n / (time.perf_counter() - t)


def latency(cm, x, n=200):
    req = cm.create_infer_request()
    req.infer({0: x})
    ts = []
    for _ in range(n):
        t = time.perf_counter()
        req.infer({0: x})
        ts.append(time.perf_counter() - t)
    return 1e3 * float(np.median(ts)), req.get_output_tensor(0).data.astype(np.float32).copy()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("models", nargs="+")
    ap.add_argument("-n", type=int, default=2000)
    ap.add_argument("--rounds", type=int, default=4)
    ap.add_argument("--streams", type=int, default=2)
    ap.add_argument("--reference", help="onnxruntime reference model (3-channel float input); default: none")
    a = ap.parse_args()
    x = np.random.default_rng(0).standard_normal((1, 3, 224, 224)).astype(np.float32)
    runs = []
    for path in a.models:
        blob, tags = compile_model(path)
        xin = stem_rewrite.prepare(tags, x)
        runs.append((os.path.basename(path), ovnpu.load(blob), xin if xin.dtype == np.uint8 else xin.astype(np.float16)))
    ref = None
    if a.reference:
        import onnxruntime as ort
        s = ort.InferenceSession(a.reference)
        ref = s.run(None, {s.get_inputs()[0].name: x})[0]
    ips = {name: [] for name, _, _ in runs}
    lat = {name: [] for name, _, _ in runs}
    for r in range(a.rounds):
        for name, cm, xin in runs:
            ips[name].append(throughput(cm, xin, a.n, a.streams))
            ms, y = latency(cm, xin)
            lat[name].append(ms)
            if r == 0 and ref is not None:
                print("%s: max diff vs onnxruntime %.3g, top-1 %d (reference %d)" % (
                    name, float(np.abs(y - ref).max()), int(y.argmax()), int(ref.argmax())), flush=True)
    for name, _, _ in runs:
        print("%-40s images/s %s  median %.0f | latency ms %s" % (
            name, ", ".join("%.0f" % v for v in ips[name]), np.median(ips[name]), ", ".join("%.2f" % v for v in lat[name])),
            flush=True)


if __name__ == "__main__":
    main()
