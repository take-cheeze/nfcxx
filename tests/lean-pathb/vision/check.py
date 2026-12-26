#!/usr/bin/env python3
"""The specification against the programs it describes: each filter by ffmpeg or OpenCV, and by ONNX Runtime on the model
that lean/Vision answers. Every pixel must be equal. This is what the proofs cannot say: that Image.lean reads the C source
right, that Onnx.lean reads the ONNX one right, and that Text.lean prints what was proved.

    check.py [ffmpeg] [opencv]     (default: both; FFMPEG=PATH is the ffmpeg to compare with)
"""
import functools
import os
import subprocess
import sys

import numpy as np
import onnxruntime as ort

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../scripts"))
import vision_onnx  # noqa: E402

rng = np.random.default_rng(7)


def images(h, w):
    noise = rng.integers(0, 256, (h, w), dtype=np.uint8)
    ends = rng.choice(np.array([0, 255], dtype=np.uint8), (h, w))  # the greatest sums, and most of the clipping
    ramp = (np.arange(h * w) % 256).astype(np.uint8).reshape(h, w)  # every value
    return [noise, ends, ramp]


def onnx_run(x, filters):
    opts = ort.SessionOptions()
    opts.log_severity_level = 3
    model = vision_onnx.build(x.shape, filters)
    s = ort.InferenceSession(model.SerializeToString(), opts, providers=["CPUExecutionProvider"])
    return s.run(None, {"v0": x[None, None]})[0][0, 0]


def ffmpeg_run(x, chain, shape=None):
    h, w = x.shape
    cmd = [os.environ.get("FFMPEG", "ffmpeg"), "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{w}x{h}", "-i", "-", "-vf", chain,
           "-pix_fmt", "gray", "-f", "rawvideo", "-"]
    got = subprocess.run(cmd, input=x.tobytes(), capture_output=True, check=True).stdout
    return np.frombuffer(got, np.uint8).reshape(shape or x.shape)


def ff_table(expr):
    """The table ffmpeg makes of a lut expression, read off a ramp."""
    ramp = np.arange(256, dtype=np.uint8).reshape(16, 16)
    return "table " + " ".join(map(str, ffmpeg_run(ramp, f"lut=c0={expr}").ravel()))


@functools.cache
def ff_border():
    """How this ffmpeg reads past the right edge in `convolution`: the source of 6.1.1 repeats the last pixel, but not all
    builds do. The kernel copies the right neighbour."""
    x = np.tile(np.arange(20, dtype=np.uint8), (8, 1))
    return {19: "ffmpeg", 18: "reflect101"}[int(ffmpeg_run(x, "convolution=0m='0 0 0 0 0 1 0 0 0'")[4, 19])]


@functools.cache
def ff_reads_rdiv():
    """Whether `rdiv` does anything: 6.1.1 sets it to 0 when it reads the matrix, and so always divides by the sum."""
    x = np.full((8, 8), 100, dtype=np.uint8)
    return int(ffmpeg_run(x, "convolution=0m='0 0 0 0 1 1 0 0 0':0rdiv=0.25")[4, 4]) == 50


def ff_conv(matrix, rdiv=None, bias=0):
    """(ffmpeg's text, ours) for a square matrix; rdiv as ffmpeg takes it when it is not given."""
    m = [int(v) for v in matrix.split()]
    r = (int(len(m) ** 0.5) - 1) // 2
    f = np.float32(rdiv) if rdiv is not None and ff_reads_rdiv() else np.float32(1.0 / (sum(m) or 1))
    num, den = float(f).as_integer_ratio()
    s = den.bit_length() - 1
    text = f"convolution=0m='{matrix}':0bias={bias}" + (f":0rdiv={rdiv}" if rdiv is not None else "")
    return text, f"ff.convolution {ff_border()} {r} {num} {s} {bias * den} {matrix}"


def outer(v):
    return " ".join(str(a * b) for a in v for b in v)


def ffmpeg_cases(h, w):
    one = [ff_conv(outer([1, 2, 1])), ff_conv(outer([1, 1, 1])), ff_conv(outer([1, 2, 3, 2, 1])),
           ff_conv(outer([1, 4, 6, 4, 1])), ff_conv(outer([1] * 7)), ff_conv("0 -1 0 -1 5 -1 0 -1 0"),
           ff_conv("1 0 -1 2 0 -2 1 0 -1", bias=128), ff_conv("-2 -1 0 -1 1 1 0 1 2"), ff_conv("1 2 1 0 0 0 -1 -2 -1", 0.25, 7),
           ff_conv(outer([1, 2, 1]), 0.1, 3)]
    one += [("negate", "negate"), ("hflip", "hflip"), ("vflip", "vflip"), ("erosion", "ff.erosion"), ("dilation", "ff.dilation")]
    one += [(f"lut=c0={e}", ff_table(e)) for e in ("val*0.8+7", "255-val*0.5", "val*val/255", "clip(val\\,16\\,235)", "val*1.7-40")]
    for ff, ours in one:
        yield ff, [ours], None
    yield "transpose=dir=cclock_flip", ["transpose"], (w, h)
    yield f"crop={w - 9}:{h - 5}:4:3:exact=1", [f"crop 3 4 {h - 5} {w - 9}"], (h - 5, w - 9)
    yield ("negate,hflip,lut=c0=val*0.8+7,erosion,dilation,vflip," + one[2][0],
           ["negate", "hflip", ff_table("val*0.8+7"), "ff.erosion", "ff.dilation", "vflip", one[2][1]], None)


def cv_cases(x):
    import cv2
    h, w = x.shape
    box = lambda r: np.ones((2 * r + 1, 2 * r + 1), np.uint8)  # noqa: E731
    yield "negate", cv2.bitwise_not(x)
    for t, m in ((100, 255), (0, 200), (254, 17)):
        for kind in ("binary", "binary_inv", "trunc", "tozero", "tozero_inv"):
            yield f"threshold {kind} {t} {m}", cv2.threshold(x, t, m, getattr(cv2, "THRESH_" + kind.upper()))[1]
    table = rng.integers(0, 256, 256, dtype=np.uint8)
    yield "table " + " ".join(map(str, table)), cv2.LUT(x, table)
    yield "vflip", cv2.flip(x, 0)
    yield "hflip", cv2.flip(x, 1)
    yield "transpose", cv2.transpose(x)
    for kind in ("reflect101", "reflect", "replicate", "wrap"):
        yield f"border {kind} 3 5 7 2", cv2.copyMakeBorder(x, 3, 5, 7, 2, getattr(cv2, "BORDER_" + kind.upper()))
    for n in (3, 5):
        yield f"cv.gaussian {n}", cv2.GaussianBlur(x, (n, n), 0)
    for r in (1, 2, 3):
        yield f"cv.blur {r}", cv2.blur(x, (2 * r + 1, 2 * r + 1))
        yield f"cv.erode {r}", cv2.erode(x, box(r))
        yield f"cv.dilate {r}", cv2.dilate(x, box(r))
    for k, d in (("0 -1 0 -1 5 -1 0 -1 0", 1), ("1 0 -1 2 0 -2 1 0 -1", 2), (outer([1, 2, 1]), 16), ("1 1 1 1 1 1 1 1 0", 8)):
        m = np.array([int(v) for v in k.split()]).reshape(3, 3)
        yield f"cv.filter2d 1 {d} {k}", cv2.filter2D(x, -1, m / d)
    chain = cv2.flip(cv2.erode(cv2.GaussianBlur(cv2.bitwise_not(cv2.flip(x, 1)), (5, 5), 0), box(1)), 0)
    yield ["hflip", "negate", "cv.gaussian 5", "cv.erode 1", "vflip"], chain


def main():
    which = sys.argv[1:] or ["ffmpeg", "opencv"]
    bad = count = 0

    def compare(name, x, filters, want):
        nonlocal bad, count
        count += 1
        try:
            got = onnx_run(x, filters)
            ok = got.shape == want.shape and np.array_equal(got, want)
            why = f"{np.count_nonzero(got != want)} pixels differ" if got.shape == want.shape else f"shape {got.shape}"
        except ValueError as e:
            ok, why = False, str(e)
        if not ok:
            bad += 1
            print(f"FAIL {name[:70]} on {x.shape}: {why}")

    for size in ((67, 50), (96, 131), (9, 16)):
        for x in images(*size):
            if "ffmpeg" in which and size[0] > 9:
                for ff, ours, shape in ffmpeg_cases(*size):
                    compare("ffmpeg " + ff, x, ours, ffmpeg_run(x, ff, shape))
            if "opencv" in which:
                for ours, want in cv_cases(x):
                    ours = [ours] if isinstance(ours, str) else ours
                    compare("opencv " + ours[0], x, ours, want)
    if "ffmpeg" in which:
        print("the border of this ffmpeg's convolution:", ff_border(), "" if ff_reads_rdiv() else "(it ignores rdiv)")
    print(f"{count - bad} of {count} comparisons are equal in every pixel ({' and '.join(which)})")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
