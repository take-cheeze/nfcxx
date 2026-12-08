"""Where the time goes in the int8 v2 kernel: the 64->64 3x3 layer at 56x56, one launch, best of 5 warm launches.

Variants of the same kernel text (same loops; only the noted instructions change):
  A      v2 as built by conv_int8_v2.py
  B      every load address masked into a 1 KB window at the input base (adds three integer ops per load)
  C      each dp4 call replaced by an add of the loaded weight word (loads and loop kept, no dp4)
  D      B and C together
Also: the same output work as eight 7-row launches, and variant A with its input buffer padded to twice the size.
The launch buffer is random data, so only the timing is meaningful.

Usage (on the NPU machine, environment as in README.md): python bench_int8.py
"""
import os
import re
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import conv_int8_v2 as v2  # noqa: E402
import conv_npu  # noqa: E402
import conv_vec as cv  # noqa: E402

C4, K, S, WP, CBLK = 16, 3, 1, 58, 64


def layout(hp_t, ho_t, wo):
    nx = hp_t * WP * C4 * 4
    nw = CBLK * K * K * C4 * 4
    npad = max((nx + nw + CBLK * 8 + 1) // 2, ho_t * wo * CBLK)
    return nx, nx + nw, npad


def variant_text(base, mode):
    t = base
    if "C" in mode:
        t = re.sub(r"%dd(\d+) = call i32 @llvm\.shave\.sau\.dp4\.v4i8\.rr\(<4 x i8> %xv, <4 x i8> %wv(\d+)\)",
                   r"%dd\1 = add i32 %ww\2, 1", t)
    if "B" in mode:
        def mask(m):
            name, src = m.group(1), m.group(2)
            return (f"  %{name}_i = ptrtoint i8* {src} to i32\n"
                    f"  %{name}_m = and i32 %{name}_i, 1020\n"
                    f"  %{name}_q = getelementptr i8, i8* %1, i32 %{name}_m\n"
                    f"  %{name} = bitcast i8* %{name}_q to i32*")
        t = re.sub(r"  %(\w+) = bitcast i8\* (%\w+) to i32\*", mask, t)
    return t


def best_time(blob, npad, nout, reps=5):
    flat = np.random.default_rng(0).standard_normal(npad).astype(np.float16)
    conv_npu.launch(blob, flat, nout)
    best = 1e9
    for _ in range(reps):
        t = time.time()
        conv_npu.launch(blob, flat, nout)
        best = min(best, time.time() - t)
    return best


def build_variant(tag, mode, hp_t, ho_t, wo, npad_override=None):
    wb, pb, npad = layout(hp_t, ho_t, wo)
    npad = npad_override or npad
    text = variant_text(v2.kernel_ll(C4, K, S, hp_t, WP, ho_t, wo, CBLK, wb, pb, npad), mode)
    blob = cv.build("mem_%s_%d_%d_%d" % (tag, hp_t, ho_t, npad), text, npad)
    return blob, npad, ho_t * wo * CBLK


def main():
    res = {}
    for tag, mode in [("A", ""), ("B", "B"), ("C", "C"), ("D", "BC")]:
        blob, npad, nout = build_variant(tag, mode, 58, 56, 56)
        res[tag] = best_time(blob, npad, nout)
        print("variant %-5s: best %.4fs" % (tag, res[tag]), flush=True)
    a = res["A"]
    print("dp4 share (A - C): %.4fs (%.0f%%)" % (a - res["C"], 100 * (a - res["C"]) / a))
    blob7, npad7, nout7 = build_variant("T7", "", 9, 7, 56)
    print("tile test: 8 x 7-row launches total %.4fs" % (8 * best_time(blob7, npad7, nout7)), flush=True)
    blob2, npad2, nout2 = build_variant("L2", "", 58, 56, 56, npad_override=2 * 200704)
    print("launch-size test: A with npad %d: %.4fs" % (npad2, best_time(blob2, npad2, nout2)), flush=True)


if __name__ == "__main__":
    main()
