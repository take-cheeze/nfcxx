#!/usr/bin/env python3
"""Milliseconds a 1080p gray frame takes: ONNX Runtime on the model lean/Vision answers, against ffmpeg's own filter and
OpenCV's function, with as many threads each (THREADS, default 4). ffmpeg is timed by its `bench` filter, so without
decoding or pipes. With VISION_OPS=LIBRARY (tools/vision-ops) the last column is the model of custom operators run by
the kernels in it, and by their definitions where it has none. `code` is
scripts/vision_host.py's program for the same model, for this machine; `AVX2` the same without AVX-512; `1 thread` on one. The outputs are compared before anything is timed. Every number is a median but ffmpeg's, which is the
mean its `bench` filter gives; what is alternated is alternated to spread the machine's noise.
"""
import functools
import os
import re
import subprocess
import sys
import time

import numpy as np
import onnxruntime as ort

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check  # noqa: E402
import vision_host  # noqa: E402
import vision_onnx  # noqa: E402

LIBRARY = os.environ.get("VISION_OPS")

H, W = 1080, 1920
THREADS = int(os.environ.get("THREADS", "4"))
ROUNDS = 3


def median_ms(f, n):
    out = []
    for _ in range(n):
        t = time.perf_counter()
        f()
        out.append(time.perf_counter() - t)
    return float(np.median(out)) * 1e3


def ffmpeg_ms(chain):
    cmd = [os.environ.get("FFMPEG", "ffmpeg"), "-hide_banner", "-filter_threads", str(THREADS), "-f", "lavfi", "-i",
           f"testsrc2=s={W}x{H}:r=60:d=0.7", "-vf", f"format=gray,bench=start,{chain},bench=stop", "-f", "null", "-"]
    err = subprocess.run(cmd, capture_output=True, text=True, check=True).stderr
    return float(re.findall(r"avg:([0-9.]+)", err)[-1]) * 1e3


def session(model, library=None):
    opts = ort.SessionOptions()
    opts.intra_op_num_threads, opts.log_severity_level = THREADS, 3
    if library:
        opts.register_custom_ops_library(library)
    return ort.InferenceSession(model.SerializeToString(), opts, providers=["CPUExecutionProvider"])


def main():
    import cv2
    cv2.setNumThreads(THREADS)
    x = check.rng.integers(0, 256, (H, W), dtype=np.uint8)
    box = np.ones((3, 3), np.uint8)
    gain, dark = check.ff_table("val*0.8+7"), check.ff_table("val*val/255")
    lut = lambda t, y: cv2.LUT(y, np.array(t.split()[1:], dtype=np.uint8))  # noqa: E731
    g3, g5, b7 = check.outer([1, 2, 1]), check.outer([1, 2, 3, 2, 1]), check.outer([1] * 7)
    cases = [("negate", ["negate"], lambda: cv2.bitwise_not(x)),
             ("lut=c0=val*0.8+7", [gain], lambda: lut(gain, x)),
             ("lut=c0=val*val/255", [dark], lambda: lut(dark, x)),
             ("hflip", ["hflip"], lambda: cv2.flip(x, 1))]
    for k in (g3, g5, b7):
        ff, ours = check.ff_conv(k)
        n = int(len(k.split()) ** 0.5)
        m = np.array(k.split(), dtype=np.float64).reshape(n, n)
        cases.append((ff, [ours], lambda m=m: cv2.filter2D(x, -1, m / m.sum())))
    cases += [("dilation", ["ff.dilation"], lambda: cv2.dilate(x, box)),
              ("erosion,dilation", ["ff.erosion", "ff.dilation"], lambda: cv2.dilate(cv2.erode(x, box), box))]
    c5 = check.ff_conv(g5)
    cases += [("negate,lut=c0=val*0.8+7,negate,lut=c0=val*0.8+7", ["negate", gain, "negate", gain],
               lambda: lut(gain, cv2.bitwise_not(lut(gain, cv2.bitwise_not(x))))),
              ("hflip,vflip," + c5[0] + ",hflip,vflip,lut=c0=val*0.8+7,crop=960:540:0:0",
               ["hflip", "vflip", c5[1], "hflip", "vflip", gain, "crop 0 0 540 960"], None)]
    print(f"{'ffmpeg filter':52s} {'ffmpeg':>8s} {'OpenCV':>8s} {'ONNX':>8s}     code  1 thread    AVX2  ONNX/code  kernels")
    for ff, ours, cv in cases:
        model = vision_onnx.build(x.shape, ours)
        codes = [vision_host.load(model, THREADS), vision_host.load(model, 1), vision_host.load(model, THREADS, ["-O3", "-mavx2", "-fopenmp"])]
        s = session(model)
        k = session(vision_onnx.build_custom(x.shape, ours), LIBRARY) if LIBRARY else None
        feed = {"x": x[None, None]}
        got = s.run(None, feed)[0][0, 0]
        assert np.array_equal(got, check.ffmpeg_run(x, ff, got.shape)), ff
        assert all(np.array_equal(got, c(x)) for c in codes), ff
        assert not k or np.array_equal(got, k.run(None, feed)[0][0, 0]), ff
        t_ff, t_cv, t_ox, t_k, t_c = [], [], [], [], [[] for _ in codes]
        for _ in range(ROUNDS):
            t_ff.append(ffmpeg_ms(ff))
            t_ox.append(median_ms(lambda: s.run(None, feed), 15))
            for c, ts in zip(codes, t_c):
                ts.append(median_ms(lambda: c(x), 25))
            if k:
                t_k.append(median_ms(lambda: k.run(None, feed), 15))
            if cv:
                t_cv.append(median_ms(cv, 15))
        a, o, c = np.median(t_ff), np.median(t_ox), [np.median(t) for t in t_c]
        name = ff if len(ff) < 52 else ff[:49] + "..."
        cv_ms, k_ms = (f"{np.median(t):.2f}" if t else "-" for t in (t_cv, t_k))
        print(f"{name:52s} {a:8.2f} {cv_ms:>8s} {o:8.2f} {c[0]:8.3f}  {c[1]:8.3f} {c[2]:7.3f} {o / c[0]:9.1f}x  {k_ms:>7s}", flush=True)

    import front
    import vision_cv
    y = np.roll(x, 3, 1)
    print(f"\n{'OpenCV function (front.py), traced':52s} {'':8s} {'OpenCV':>8s} {'ONNX':>8s}     code  1 thread    AVX2  ONNX/code")
    one, two = front.functions()
    for name, f, images in (("unsharp", one["unsharp"], [x]), ("document", one["document"], [x]), ("BLACKHAT", one["BLACKHAT"], [x]),
                            ("motion", two["motion"], [x, y])):
        model = vision_cv.trace(functools.partial(f, vision_cv), *(i.shape for i in images))
        codes = [vision_host.load(model, THREADS), vision_host.load(model, 1), vision_host.load(model, THREADS, ["-O3", "-mavx2", "-fopenmp"])]
        s = session(model)
        feed = {i.name: v[None, None] for i, v in zip(s.get_inputs(), images)}
        assert all(np.array_equal(f(cv2, *images), g) for g in [s.run(None, feed)[0][0, 0], *(c(*images) for c in codes)]), name
        cv, o, *c = (median_ms(g, 25) for g in (lambda: f(cv2, *images), lambda: s.run(None, feed), *(functools.partial(c, *images) for c in codes)))
        print(f"{name:52s} {'':8s} {cv:8.2f} {o:8.2f} {c[0]:8.3f}  {c[1]:8.3f} {c[2]:7.3f} {o / c[0]:9.1f}x", flush=True)


if __name__ == "__main__":
    main()
