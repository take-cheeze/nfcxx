"""Run one conv of a QDQ-quantized model (onnxsim's ResNet50) on the NPU with an int8 SAU dot-product kernel, and
check it against a float64 conv of the dequantized values (the QDQ graph's own math).

Usage (on the NPU machine, environment as in README.md):
  python conv_int8_run.py MODEL_QDQ.onnx CONV_INDEX HIN [--kernel v1|v2|v2u|v3|v4] [--repeat N]

Kernels (all take the same packed launch buffer, see conv_int8.py):
  v1   one output channel per pass (conv_int8.py)
  v2   4 output channels per pass, input word reused across the 4, pointer-walking reduction (conv_int8_v2.py)
  v2u  v2 with the c4 loop unrolled by 4 (conv_int8_v2u.py)
  v3   v2 with two channels per pass on sacc0/sacc1 (conv_int8_v3.py)
  v4   two adjacent output pixels x 4 channels per pass (conv_int8_v4.py; needs an even output width)
"""
import argparse
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import conv_int8 as ci  # noqa: E402
import conv_int8_v2 as v2  # noqa: E402
import conv_int8_v2u as v2u  # noqa: E402
import conv_int8_v3 as v3  # noqa: E402
import conv_int8_v4 as v4  # noqa: E402
import conv_npu  # noqa: E402
import conv_vec as cv  # noqa: E402
import qdq_params  # noqa: E402

LIMIT = 262144
GEN = {"v1": ci, "v2": v2, "v2u": v2u, "v3": v3, "v4": v4}


def plan(kernel, cin4, cout, k, wp, stride, ho, wo):
    limit = 180000 if kernel == "v4" else LIMIT
    step = 1 if kernel == "v1" else 2 if kernel == "v3" else 4
    for ho_t in sorted([d for d in range(1, ho + 1) if ho % d == 0], reverse=True):
        hp_t = (ho_t - 1) * stride + k
        for cblk in sorted([c for c in range(1, cout + 1) if cout % c == 0 and c % step == 0], reverse=True):
            nx = hp_t * wp * cin4 * 4
            nw = cblk * k * k * cin4 * 4
            npad = max((nx + nw + cblk * 8 + 1) // 2, ho_t * wo * cblk)
            if npad <= limit:
                return ho_t, hp_t, cblk, nx, nw, npad
    raise RuntimeError("no tile fits")


def run(p, x, kernel="v2"):
    """x: (cin, hin, hin) float32. Returns ((cout, ho, ho) float32 from the NPU, launches)."""
    cout, cin, k, _ = p["wq"].shape
    cin4 = -(-cin // 4)
    s, pad, sx, zx = p["stride"], p["pad"], p["sx"], p["zx"]
    xq = np.clip(np.round(x / sx) + zx, 0, 255).astype(np.int64)
    xpad = np.full((cin4 * 4, x.shape[1] + 2 * pad, x.shape[2] + 2 * pad), np.int8(zx - 128), dtype=np.int8)
    xpad[:cin, pad:pad + x.shape[1], pad:pad + x.shape[2]] = (xq - 128).astype(np.int8)  # pad value = real zero
    hp, wp = xpad.shape[1], xpad.shape[2]
    ho = wo = (hp - k) // s + 1
    if kernel == "v4" and wo % 2:
        kernel = "v2"
    ho_t, hp_t, cblk, nx, nw, npad = plan(kernel, cin4, cout, k, wp, s, ho, wo)
    wb, pb = nx, nx + nw
    xbytes = np.ascontiguousarray(xpad.transpose(1, 2, 0)).reshape(hp, wp, cin4, 4)  # [y][x][c4][4]
    wpad = np.zeros((cout, k, k, cin4 * 4), dtype=np.int8)
    wpad[:, :, :, :cin] = p["wq"].transpose(0, 2, 3, 1).astype(np.int8)
    wbytes = wpad.reshape(cout, k, k, cin4, 4)  # [o][kh][kw][c4][4]
    sw = p["sw"].astype(np.float64)
    sumw = p["wq"].reshape(cout, -1).sum(axis=1).astype(np.float64)
    s_o = (sx * sw).astype(np.float32)
    b_o = ((128 - zx) * sumw * sx * sw + p["bias"]).astype(np.float32)
    key = "int8%s_c4_%d_k%d_s%d_hp%d_wp%d_ho%d_b%d" % (kernel, cin4, k, s, hp_t, wp, ho_t, cblk)
    blob = cv.build(key, GEN[kernel].kernel_ll(cin4, k, s, hp_t, wp, ho_t, wo, cblk, wb, pb, npad), npad)
    out = np.zeros((cout, ho, wo), dtype=np.float32)
    launches = 0
    for ob in range(0, cout, cblk):
        for r0 in range(0, ho, ho_t):
            buf = np.zeros(npad * 2, dtype=np.uint8)
            xs = xbytes[r0 * s:r0 * s + hp_t].reshape(-1).view(np.uint8)
            buf[:xs.size] = xs
            ws = wbytes[ob:ob + cblk].reshape(-1).view(np.uint8)
            buf[wb:wb + ws.size] = ws
            ps = np.stack([s_o[ob:ob + cblk], b_o[ob:ob + cblk]], axis=1).reshape(-1).view(np.uint8)
            buf[pb:pb + ps.size] = ps
            got = conv_npu.launch(blob, buf.view(np.float16), ho_t * wo * cblk)
            out[ob:ob + cblk, r0:r0 + ho_t, :] = got.reshape(ho_t, wo, cblk).transpose(2, 0, 1)
            launches += 1
    return out, launches


def reference(p, x):
    sx, zx = p["sx"], p["zx"]
    xdeq = sx * (np.clip(np.round(x / sx) + zx, 0, 255) - zx)
    wdeq = p["wq"] * p["sw"].astype(np.float64)[:, None, None, None]
    pad, s = p["pad"], p["stride"]
    xpd = np.pad(xdeq.astype(np.float64), ((0, 0), (pad, pad), (pad, pad)))
    k = wdeq.shape[2]
    ho = (xpd.shape[1] - k) // s + 1
    ref = np.zeros((wdeq.shape[0], ho, ho))
    for i in range(k):
        for j in range(k):
            ref += np.einsum("oc,chw->ohw", wdeq[:, :, i, j], xpd[:, i:i + s * ho:s, j:j + s * ho:s])
    return ref + np.asarray(p["bias"], np.float64)[:, None, None]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("model")
    ap.add_argument("index", type=int)
    ap.add_argument("hin", type=int)
    ap.add_argument("--kernel", choices=sorted(GEN), default="v2")
    ap.add_argument("--repeat", type=int, default=3)
    args = ap.parse_args()
    p = qdq_params.load(args.model)[args.index]
    cout, cin, k, _ = p["wq"].shape
    x = np.random.default_rng(7).standard_normal((cin, args.hin, args.hin)).astype(np.float32) * 2.0
    got, launches = run(p, x, args.kernel)
    ts = []
    for _ in range(args.repeat):
        t = time.time()
        run(p, x, args.kernel)
        ts.append(time.time() - t)
    ref = reference(p, x)
    d = np.abs(got - ref)
    rel = d.max() / np.abs(ref).max()
    print("conv %d (cin %d cout %d k %d s %d pad %d) hin %d kernel %s | %d launches, best %.3fs | max abs diff %.4g "
          "(ref max %.4g, rel %.2g) %s" % (args.index, cin, cout, k, p["stride"], p["pad"], args.hin, args.kernel,
                                          launches, min(ts), d.max(), np.abs(ref).max(), rel,
                                          "PASS" if rel < 1e-2 else "FAIL"), flush=True)
    return 0 if rel < 1e-2 else 1


if __name__ == "__main__":
    sys.exit(main())
