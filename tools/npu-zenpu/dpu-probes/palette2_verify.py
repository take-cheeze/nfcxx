"""[S, K] x [K, N] in a program of ours (RMSNorm stage + linear): int4 palette (wt_plt_cfg 3, the compiler's template)
against the same template patched to a 2-bit palette (wt_plt_cfg 2: indices into the palette's first 4 entries,
0 1 2 3; four a byte, the first in the lowest bits), records re-pointed; p2m packs the first in the highest bits
(wrong on the device). Usage: NPU_COMPILER_SRC=... python palette2_verify.py S K N"""
import struct
import sys
import tempfile

import blob_sched as B
import layer_program as LP
import linear_block as LB
import mixed_verify as MV
import mlp_verify as MLP
import numpy as np

zenpu = MLP.zenpu
work = tempfile.mkdtemp(prefix="palette2_")
rng = np.random.default_rng(1)
S, K, N = (int(a) for a in sys.argv[1:4])
regs = B.Registers(MLP.layouts)
skeleton = MV.compile_graph(work, 4, 160, rng.integers(-127, 128, (2560, 160)).astype(np.int8),
                            (rng.uniform(0.5, 1.5, 160) * 0.01).astype(np.float16))
rms = MLP.ST.Kernel(skeleton, MLP.layouts, 0, 0)
c = LB.chunk(K, N, int4=True)
tpath = MLP.linear_template4(work, S, K, c, rng)
orig = LB.Template


class Two(orig):
    msb = False

    def __init__(self, *a, **k):
        super().__init__(*a, **k)
        inv = bytearray(self.inv)
        regs.set(B.INV, inv, "kernel_pad_cfg.wt_plt_cfg", 2)
        self.inv = bytes(inv)
        self.wbytes = 16 * self.c + K * self.c // 4

    def weight_block(self, q, lo, hi, at):
        cout = hi - lo
        block = bytearray(self.wbytes if cout == self.c else 16 * cout + K * cout // 4)
        for o in range(cout):
            struct.pack_into("<I", block, 16 * o, at + 16 * cout + o * K // 4)
            struct.pack_into("<I", block, 16 * o + 4, 0xFFFFFF)
            block[16 * o + 8:16 * o + 16] = np.float32(q["w_scale"][lo + o]).tobytes() + np.float32(0).tobytes()
        codes = np.asarray(q["weights"][lo:hi]).reshape(cout, K).astype(np.uint8).reshape(-1, 4).astype(np.uint16)
        sh = [6, 4, 2, 0] if self.msb else [0, 2, 4, 6]
        raw = np.bitwise_or.reduce(codes << np.array(sh, np.uint16), axis=1).astype(np.uint8).tobytes()
        block[16 * cout:16 * cout + len(raw)] = raw
        return bytes(block)


def build(T, codes, scale):
    q = {"weights": codes.reshape(N, K, 1, 1), "w_scale": scale, "bias": None}
    LP.LB.Template = T
    try:
        p = LP.Program(skeleton, MLP.layouts)
        p.buffer("x", S * K * 2, "input")
        p.buffer("g", K * 2, "constant", np.ones(K, np.float16))
        p.buffer("xn", S * K * 2)
        half = S // 2
        p.shave([(rms, u, [("x", u * half * K * 2, (K, half), None), ("g", 0, (K, 1), None), ("xn", u * half * K * 2, (K, half), None)], None)
                 for u in range(2)])
        p.linear(tpath, q, "xn", "output")
        return p.build(S, (S, K), (S, N))
    finally:
        LP.LB.Template = orig


x = rng.standard_normal((S, K)).astype(np.float16)
xf = x.astype(np.float32)
xf = xf / np.sqrt((xf * xf).mean(-1, keepdims=True) + 1e-6)
scale = (rng.uniform(0.5, 1.5, N) / np.sqrt(K) / 4).astype(np.float32)
c4 = rng.integers(-8, 8, (N, K)).astype(np.int8)
c2 = rng.integers(0, 4, (N, K)).astype(np.int8)
blobs = {"p4": (build(orig, c4, scale), c4)}
for msb in (False, True):
    Two.msb = msb
    blobs["p2" + ("m" if msb else "")] = (build(Two, c2, scale), c2)
ok = []
for name, (blob, codes) in blobs.items():
    ref = xf @ (codes.astype(np.float32) * scale[:, None]).T
    try:
        y = zenpu.infer_tool(blob, x, timeout=20)[0].astype(np.float32).reshape(S, N)
        print("%-4s weights %.1f MB, rel error %.5f" % (name, (16 * N + K * N // (2 if name == "p4" else 4)) / 1e6,
                                                        np.abs(y - ref).max() / np.abs(ref).max()), flush=True)
        ok.append(name)
    except zenpu.ZeError as err:
        print("%-4s DEVICE ERROR %s" % (name, err), flush=True)
for r in range(3):
    print(" ".join("%s %.3f ms" % (n, t) for n, t in zip(ok, MV.timed([blobs[n][0] for n in ok], x))), flush=True)
