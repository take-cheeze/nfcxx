"""Compile one model with several NPU compiler settings and time each blob on the NPU.

Each VARIANT is a value for NPU_COMPILATION_MODE_PARAMS ("default" for none), passed to compile_tool in a config file.
The driver's compiler accepts only its public options (see "Compiler options" in README.md); any other option is
dropped with a warning in the compile log, and the blob comes out byte-identical to the default.

Per variant it prints the blob size, the throughput with --streams async infer requests, the latency of one
synchronous request, and the largest output difference against the first variant on the same random input (so a
setting that changes the results shows up).

Usage:
  python compile_knobs.py MODEL.onnx|MODEL.xml default optimization-level=2 "enable-activation-sparsity=false" \
      [--precision FP16] [--streams 2] [-n 200]
"""
import argparse
import hashlib
import os
import subprocess
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ovnpu  # noqa: E402


def compile_variant(model, params, precision):
    """Compile MODEL (a path) with the given NPU_COMPILATION_MODE_PARAMS. Returns (blob path, seconds)."""
    key = hashlib.sha1(("%s|%s|%s|%d" % (model, params, precision, os.path.getmtime(model))).encode()).hexdigest()[:16]
    base = os.path.join(ovnpu.cache_dir(), "knob_" + key)
    with open(base + ".cfg", "w") as f:
        if params:
            f.write("NPU_COMPILATION_MODE_PARAMS %s\n" % params)
    tool = ovnpu.compile_tool()
    tool_dir = os.path.dirname(os.path.abspath(tool))
    env = dict(os.environ, LD_LIBRARY_PATH=tool_dir + ":" + os.environ.get("LD_LIBRARY_PATH", ""))
    t = time.time()
    r = subprocess.run([tool, "-m", os.path.abspath(model), "-d", "NPU", "-o", base + ".blob", "-ip", precision,
                        "-op", precision, "-c", base + ".cfg"], capture_output=True, text=True, cwd=tool_dir, env=env)
    if r.returncode != 0:
        raise RuntimeError((r.stderr or r.stdout)[-400:])
    return base + ".blob", time.time() - t


def bench(blob, dtype, n, streams):
    import openvino as ov
    cm = ovnpu.load(blob)
    x = np.random.default_rng(0).standard_normal(tuple(cm.inputs[0].shape)).astype(dtype)
    q = ov.AsyncInferQueue(cm, streams)
    q.set_callback(lambda req, i: None)
    for _ in range(4 * streams):
        q.start_async({0: x})
    q.wait_all()
    t = time.perf_counter()
    for _ in range(n):
        q.start_async({0: x})
    q.wait_all()
    ips = n / (time.perf_counter() - t)
    req = cm.create_infer_request()
    req.infer({0: x})
    t = time.perf_counter()
    for _ in range(50):
        req.infer({0: x})
    lat = (time.perf_counter() - t) / 50
    return ips, lat * 1e3, req.get_output_tensor(0).data.astype(np.float32).copy()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("model")
    ap.add_argument("variants", nargs="+")
    ap.add_argument("--precision", choices=("FP16", "FP32"), default="FP16", help="NPU IO precision")
    ap.add_argument("--streams", type=int, default=2)
    ap.add_argument("-n", type=int, default=200, help="inferences for the throughput figure")
    args = ap.parse_args()
    dtype = np.float16 if args.precision == "FP16" else np.float32
    ref = None
    for v in args.variants:
        try:
            blob, secs = compile_variant(args.model, "" if v == "default" else v, args.precision)
        except RuntimeError as e:
            print("%-50s compile failed: %s" % (v, str(e).strip().splitlines()[-1]), flush=True)
            continue
        ips, lat, y = bench(blob, dtype, args.n, args.streams)
        ref = y if ref is None else ref
        print("%-50s blob %6.1f MB  compile %5.1f s  %7.1f img/s  latency %.2f ms  max diff %.3g  top-1 %d" % (
            v, os.path.getsize(blob) / 1e6, secs, ips, lat, float(np.abs(y - ref).max()), int(y.argmax())),
            flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
