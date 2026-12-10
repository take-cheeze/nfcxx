"""Device check: attention's core for a batched pass (plamo_batch.py's 32 rows, each its own sequence), as a program of
ours against the compiler's blob of the same folded-GQA graph (../plamo3: plamo3_onnx.FOLD_GQA).

Both take the RoPE'd queries q [4, 6 S, 128] (a KV head's 6 query heads as 6 S rows, head-major), the step's k and v
[4, S, 128], the caches [4, Cn, 128] (ours: v transposed, [4, 128, Cn]) and the mask [S, S + Cn] (a row sees its own
sequence's slots); both give o's input [S, 24 x 128].

Ours, head by head: q x k^T through a table (the step's k rows on chip, the cache's streamed like weights), the mask
added to each query head's S rows (6 DPU adds of [S, L]: the mask differs by row, not by head), Softmax (SHAVE),
p x v of the streamed v^T rows (the step's v moved into its first S columns, transposed), then 24 transfers into
[S, 3072].

Usage: NPU_COMPILER_SRC=... python batch_attn.py [S:Cn ...]   (default 32:1024; the NPU driver only; ../zenpu.py)
"""
import os
import sys
import tempfile

import attn_layer_verify as A
import attn_verify as AV
import chain_decode as C
import layer_program as LP
import mlp_verify as MLP
import numpy as np
import shave_task as ST
from onnx import TensorProto as TP
from onnx import helper as h
from onnx import numpy_helper as nh

NKV, G, HD = A.NKV, A.G, A.HD
NH, E = NKV * G, 2
vi = lambda n, s: h.make_tensor_value_info(n, TP.FLOAT16, s)  # noqa: E731


def layout(S, Cn):
    """Offsets of our input's parts, the size of its head part (loaded on chip) and its whole size."""
    L, R = S + Cn, G * S
    at, offs = 0, {}
    parts = [("q", NKV * R * HD * E), ("kr", NKV * S * HD * E), ("vn", NKV * S * HD * E), ("tk", NKV * L * 16),
             ("mask", S * L * E), ("kc", NKV * Cn * HD * E), ("vtc", NKV * HD * Cn * E)]
    for name, size in parts:
        if name == "kc":
            head = at
        offs[name] = at
        at += -(-size // A.ALIGN) * A.ALIGN
    return offs, head, at


def compiler_graph(work, S, Cn):
    """plamo3_onnx's folded attention core: Concat of the caches and the step's k and v, MatMul, scale, the mask
    repeated for the 6 query heads, Softmax, MatMul, o's input [S, 3072]."""
    L, R = S + Cn, G * S
    nodes = [h.make_node("Concat", ["kc", "k"], ["ka"], axis=1), h.make_node("Concat", ["vc", "v"], ["va"], axis=1),
             h.make_node("Transpose", ["ka"], ["kt"], perm=[0, 2, 1]), h.make_node("MatMul", ["q", "kt"], ["s0"]),
             h.make_node("Mul", ["s0", "sc"], ["s1"]), h.make_node("Concat", ["m"] * G, ["mg"], axis=0),
             h.make_node("Add", ["s1", "mg"], ["s2"]), h.make_node("Softmax", ["s2"], ["p"], axis=-1),
             h.make_node("MatMul", ["p", "va"], ["o0"]), h.make_node("Reshape", ["o0", "r4"], ["o1"]),
             h.make_node("Transpose", ["o1"], ["o2"], perm=[2, 0, 1, 3]), h.make_node("Reshape", ["o2", "r2"], ["o"])]
    inits = [nh.from_array(np.asarray(1 / np.sqrt(HD), np.float16), "sc"),
             nh.from_array(np.array([NKV, G, S, HD], np.int64), "r4"), nh.from_array(np.array([S, NH * HD], np.int64), "r2")]
    ins = [vi("q", [NKV, R, HD]), vi("kc", [NKV, Cn, HD]), vi("vc", [NKV, Cn, HD]), vi("k", [NKV, S, HD]),
           vi("v", [NKV, S, HD]), vi("m", [S, L])]
    return MLP.compile_model(work, "battn_%d_%d" % (S, Cn), nodes, ins, [vi("o", [S, NH * HD])], inits)


def kernels(work, S, Cn):
    L, R = S + Cn, G * S
    skeleton = MLP.MV.compile_graph(work, 4, 160, np.zeros((2560, 160), np.int8), np.full(160, 0.01, np.float16))
    k = {"softmax": A.softmax_kernel(work), "qk": AV.product_template(work, R, HD, L), "pv": AV.product_template(work, R, L, HD),
         "mask": A.add_template(work, S, L)}
    for name, (K, N_) in (("qk", (HD, L)), ("pv", (L, HD))):
        if (k[name].R, k[name].K, k[name].N) != (R, K, N_):
            raise ValueError("the compiler's %s is not one task of [%d, %d] x [%d, %d] a head" % (name, R, K, K, N_))
    return skeleton, k


def program(skeleton, k, S, Cn):
    """Our program, the host's maker of q x k^T's table and the end of on-chip memory used."""
    e, L, R = E, S + Cn, G * S
    offs, head, size = layout(S, Cn)
    p = LP.Program(skeleton, layouts)
    p.buffer("in", head, "input")
    p.weights(HD * L * e)
    p.buffer("s", R * L * e)
    p.buffer("pr", R * L * e)
    p.alias("o", "in", offs["q"])  # head hh's output over its queries (its q x k^T has read them)
    p.alias("oc", "s")  # o's input [S, 3072] where the scores were, after the last p x v
    bufs = {}

    def softmax(n_rows):
        p.shave([(k["softmax"], u, [(name, r0 * L * e, (L, n), None) for name in ("s", "pr")], ST.softmax_scalars(L, n))
                 for u, r0, n in A.tiles(n_rows)])

    for hh in range(NKV):
        bufs["k", hh] = p.stream(k["qk"], (("in", offs["q"] + hh * R * HD * e), ("in", offs["tk"] + hh * L * 16), "s"),
                                 offs["kc"] + hh * Cn * HD * e, Cn * HD * e)
        for g in range(G):
            p.add(k["mask"], ("s", g * S * L * e), ("in", offs["mask"]), ("s", g * S * L * e))
        softmax(R)
        buf = p.turn()
        p.copy([(("in", offs["vn"] + hh * S * HD * e), (buf, 0), S * HD * e, ((HD, L * e), (S, e)))])
        bufs["v", hh] = p.stream(k["pv"], ("pr", ("tp", hh * HD * 16), ("o", hh * R * HD * e)),
                                 offs["vtc"] + hh * HD * Cn * e, HD * Cn * e, S * e, (HD, L * e))
    p.copy([(("o", hd * S * HD * e), ("oc", hd * HD * e), S * HD * e, (S, NH * HD * e)) for hd in range(NH)])
    places = p.sp.places
    tp = LP.TableTask.table([places[bufs["v", hh]] + d * L * e for hh in range(NKV) for d in range(HD)])
    p.buffer("tp", len(tp), "constant", tp)
    p.store("oc", 0, S * NH * HD * e)
    blob = p.build(S, (S, size // (S * e)), (S, NH * HD))

    def row(hh, j):
        if j < S:
            return places["in"] + offs["kr"] + (hh * S + j) * HD * e
        return places[bufs["k", hh]] + (j - S) * HD * e

    tk = LP.TableTask.table([row(hh, j) for hh in range(NKV) for j in range(L)], 1 / np.sqrt(HD), np.zeros(NKV * L, np.float32))
    return blob, tk, p.sp.at


def inputs(rng, S, Cn, tk):
    """Random q, k, v, caches and a batched mask: row s sees itself and a random 1/S of the cache slots."""
    L, R = S + Cn, G * S
    q = rng.standard_normal((NKV, R, HD)).astype(np.float16)
    kn, vn = (rng.standard_normal((NKV, S, HD)).astype(np.float16) for _ in range(2))
    kc, vc = (rng.standard_normal((NKV, Cn, HD)).astype(np.float16) for _ in range(2))
    mask = np.full((S, L), -65504, np.float16)
    mask[np.arange(S), np.arange(S)] = 0
    seq = rng.integers(0, S, Cn)
    mask[:, S:][seq[None, :] == np.arange(S)[:, None]] = 0
    offs, _, size = layout(S, Cn)
    raw = bytearray(size)
    for name, arr in (("q", q), ("kr", kn), ("vn", vn), ("mask", mask), ("kc", kc), ("vtc", vc.transpose(0, 2, 1))):
        b = np.ascontiguousarray(arr).tobytes()
        raw[offs[name]:offs[name] + len(b)] = b
    raw[offs["tk"]:offs["tk"] + len(tk)] = tk
    return (q, kn, vn, kc, vc, mask), np.frombuffer(bytes(raw), np.float16)


def reference(q, kn, vn, kc, vc, mask):
    S = kn.shape[1]
    ka = np.concatenate([kn, kc], 1).astype(np.float32)  # ours: the step's keys first; the compiler's: last
    va = np.concatenate([vn, vc], 1).astype(np.float32)
    s = q.astype(np.float32) @ ka.transpose(0, 2, 1) / np.sqrt(HD) + np.tile(mask.astype(np.float32), (G, 1))
    s = np.exp(s - s.max(-1, keepdims=True))
    o = (s / s.sum(-1, keepdims=True)) @ va  # [4, 6 S, 128]
    return o.reshape(NKV, G, S, HD).transpose(2, 0, 1, 3).reshape(S, NH * HD)


def main():
    work = tempfile.mkdtemp(prefix="batch_attn_")
    rng = np.random.default_rng(5)
    for arg in sys.argv[1:] or ["32:1024"]:
        S, Cn = map(int, arg.split(":"))
        skeleton, k = kernels(work, S, Cn)
        ours, tk, end = program(skeleton, k, S, Cn)
        theirs = open(compiler_graph(work, S, Cn), "rb").read()
        (q, kn, vn, kc, vc, mask), xin = inputs(rng, S, Cn, tk)
        ref = reference(q, kn, vn, kc, vc, mask)
        # the compiler's keys are cache then step: the mask's columns follow
        theirs_in = [q, kc, vc, kn, vn, np.concatenate([mask[:, S:], mask[:, :S]], 1)]
        y = MLP.zenpu.infer_tool(ours, xin, timeout=20)[0].astype(np.float32).reshape(S, NH * HD)
        z = MLP.zenpu.infer_tool(theirs, *theirs_in)[0].astype(np.float32).reshape(S, NH * HD)
        rel = lambda a: np.abs(a - ref).max() / np.abs(ref).max()  # noqa: E731
        for r in range(2):
            t = AV.timed([(ours, [xin]), (theirs, theirs_in)])
            print("S %d C %d (on chip to 0x%x): error ours %.5f, compiler's %.5f | ours %.3f ms, compiler's %.3f ms" % (
                S, Cn, end, rel(y), rel(z), *t), flush=True)


layouts = C.load_layouts(os.environ["NPU_COMPILER_SRC"])
if __name__ == "__main__":
    main()
