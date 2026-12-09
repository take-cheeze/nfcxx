#!/usr/bin/env python3
"""Export PLaMo 3 as row-block ONNX programs for a v68+ cDSP (Radxa Dragon Q8B) in the form ../qwen3/export_blocks.py found
fastest there: group-wise int4 matrices the tinygrad fork lowers to its threaded HMX int4 GEMM (ONNX_Q4_HMX=1), no column
splits, the q/k norm and RoPE on [rows, heads, hd] before the transpose to heads (vector code instead of scalar), KV caches
resident on the device (wsel / wmask write the block's rows), and optionally two int4 terms per matrix (the second
quantizes the first's residual), fused into one GEMM where the stacked K fits the kernel.

Inputs and outputs are those of plamo3_onnx.build_block(state=True), so run_phone_spec.py's block_inputs drives them.

  export_q8b.py CHECKPOINT OUT_DIR [--chunk 8] [--rows 32] [--cache-len 256] [--terms 1|2|0] [--fuse-terms] [--qdir GPTQ]
               [--head 1] [--concat-attn]
"""

import argparse
import os
import sys

import numpy as np
from onnx import TensorProto as T
from onnx import helper as h

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "common"))
sys.path.insert(0, os.path.join(HERE, "..", "qwen3"))

import plamo3_onnx as P  # noqa: E402
import plamo3_reference as R  # noqa: E402
from export_blocks import Q4_MAX_K, dequant_g128, quant_g128  # noqa: E402

MAX_POS = 4096
KEYS = {
    "qkv": "mixer.qkv_proj.weight",
    "o": "mixer.o_proj.weight",
    "gu": "mlp.gate_up_proj.weight",
    "d": "mlp.down_proj.weight",
}


def layer_body(b, m, c, i, hidden, rope_cs, past_k, past_v, mask, rows, terms, qdir, fuse_terms, kt_cache=False, split_attn=False, past_k_len=0,
               block_mask=False):
    nh, nkv, hd, inter = m.nh, m.nkv, m.hd, m.I
    g = nh // nkv
    p = f"model.layers.layers.{i}."
    z = np.load(os.path.join(qdir, f"{i:02d}.npz")) if qdir else None

    def mm(x, key):
        B = np.ascontiguousarray(m.w(p + KEYS[key]).T, dtype=np.float32)  # [in, out]
        name = f"l{i}_w_{key}"
        if not terms:
            return b.node("MatMul", [x, b.const(name, B)])
        fuse = fuse_terms and terms > 1 and terms * B.shape[0] <= Q4_MAX_K
        y, qs, ss = None, [], []
        for t in range(terms):
            if t == 0 and z is not None:  # GPTQ codes [out, in] -> [in, out]
                q, s = z[key + "_q"].T.astype(np.int8), z[key + "_s"].astype(np.float32)
            else:
                q, s = quant_g128(B)
            B = B - dequant_g128(q, s)
            if fuse:
                qs.append(q)
                ss.append(s)
                continue
            pr = b.node("MatMul", [x, P._qconst4_grouped(b, f"{name}_t{t}" if t else name, q, s)])
            y = pr if y is None else b.node("Add", [y, pr])
        if fuse:
            xs = b.node("Concat", [x] * terms, axis=-1)
            return b.node("MatMul", [xs, P._qconst4_grouped(b, name, np.concatenate(qs), np.concatenate(ss))])
        return y

    def gain(name, off):
        return b.const(f"l{i}_{name}", (off + m.w(p + name + ".weight")).astype(np.float32))

    cos3, sin3 = rope_cs[(i + 1) % m.pattern == 0]

    def rope(x):
        x1 = b.node("Slice", [x, c["s0"], c["sh"], c["axl"]])
        x2 = b.node("Slice", [x, c["sh"], c["shd"], c["axl"]])
        rot = b.node("Concat", [b.node("Neg", [x2]), x1], axis=-1)
        return b.node("Add", [b.node("Mul", [x, cos3]), b.node("Mul", [rot, sin3])])

    q_dim, k_dim = nh * hd, nkv * hd
    shape_q = b.const(f"l{i}_rq", np.array([rows, nh, hd], np.int64))
    shape_kv = b.const(f"l{i}_rkv", np.array([rows, nkv, hd], np.int64))
    shape_qg = b.const(f"l{i}_rqg", np.array([nkv, g, rows, hd], np.int64))
    shape_att = b.const(f"l{i}_ratt", np.array([rows, q_dim], np.int64))
    x = b.rms(hidden, gain("pre_mixer_norm", 1.0), c["eps"])
    qkv = mm(x, "qkv")
    q, k, v = b.node_multi("Split", [qkv, b.const(f"l{i}_sqkv", np.array([q_dim, k_dim, k_dim], np.int64))], 3, axis=-1)
    q = b.node("Transpose", [rope(b.rms(b.node("Reshape", [q, shape_q]), gain("mixer.q_norm", 1.0), c["eps"]))],
               perm=[1, 0, 2])
    k = b.node("Transpose", [rope(b.rms(b.node("Reshape", [k, shape_kv]), gain("mixer.k_norm", 1.0), c["eps"]))],
               perm=[1, 0, 2])
    v = b.node("Transpose", [b.node("Reshape", [v, shape_kv])], perm=[1, 0, 2])
    qg = b.node("Reshape", [q, shape_qg])
    if split_attn:
        # no concat at all: the cache (C slots, K kept as [nkv, hd, C]) and the block's own keys are two score matrices sharing
        # one softmax -- a max over both, exp, and the two P @ V products summed and divided by both sums. Every axis stays a
        # multiple of 32 (C = 256): concatenating 248 cached and 8 new keys split a vector and became lane-by-lane code
        kt_n = b.node("Transpose", [k], perm=[0, 2, 1])  # [nkv, hd, rows]
        # The block's own keys take a constant causal mask: the host's is causal for the real rows, and padding rows'
        # outputs are dropped. With block_mask (--batch), the host's columns instead: rows of several sequences share a pass,
        # and a row sees only its own sequence's rows
        mask_c = b.node("Slice", [mask, b.const(f"l{i}_m0", np.array([0], np.int64)),
                                  b.const(f"l{i}_mc", np.array([past_k_len], np.int64)), c["axl"]])
        if block_mask:
            mask_n = b.node("Slice", [mask, b.const(f"l{i}_mc0", np.array([past_k_len], np.int64)),
                                      b.const(f"l{i}_mc1", np.array([past_k_len + rows], np.int64)), c["axl"]])
        else:
            mask_n = b.const(f"l{i}_causal", np.where(np.tri(rows, dtype=bool), 0.0, -1e9).astype(np.float32))
        s_c = b.node("Add", [b.node("Mul", [b.node("MatMul", [qg, b.node("Unsqueeze", [past_k, c["ax1"]])]), c["scale"]]), mask_c])
        # the block's own keys (8): products on the vector unit, not the HMX. As MatMuls with N = 8, the kernels consuming
        # their output read it wrongly on the device (the scores' max over rows 1-4 saw only key 0), though the MatMul's
        # own output, read back as a graph output, was right
        ax3, ax12 = b.const(f"l{i}_ax3", np.array([3], np.int64)), b.const(f"l{i}_ax12", np.array([1, 2], np.int64))
        k5 = b.node("Unsqueeze", [k, ax12])  # [nkv, 1, 1, rows, hd]
        qk_n = b.node("ReduceSum", [b.node("Mul", [b.node("Unsqueeze", [qg, ax3]), k5]), c["axl"]], keepdims=0)
        s_n = b.node("Add", [b.node("Mul", [qk_n, c["scale"]]), mask_n])
        mx = b.node("Max", [b.node("ReduceMax", [s_c], axes=[-1], keepdims=1), b.node("ReduceMax", [s_n], axes=[-1], keepdims=1)])
        e_c = b.node("Exp", [b.node("Sub", [s_c, mx])])
        e_n = b.node("Exp", [b.node("Sub", [s_n, mx])])
        den = b.node("Add", [b.node("ReduceSum", [e_c, c["axl"]], keepdims=1), b.node("ReduceSum", [e_n, c["axl"]], keepdims=1)])
        pv = b.node("Add", [b.node("MatMul", [e_c, b.node("Unsqueeze", [past_v, c["ax1"]])]),
                            b.node("ReduceSum", [b.node("Mul", [b.node("Unsqueeze", [e_n, c["axl"]]),
                                                                b.node("Unsqueeze", [v, ax12])]),
                                                 b.const(f"l{i}_axm2", np.array([-2], np.int64))], keepdims=0)])
        att = b.node("Div", [pv, den])
        att = b.node("Reshape", [b.node("Transpose", [att], perm=[2, 0, 1, 3]), shape_att])
        k = kt_n
    else:
        kall = b.node("Concat", [past_k, k], axis=1)  # [nkv, C + rows, hd]
        kt = b.node("Transpose", [b.node("Unsqueeze", [kall, c["ax1"]])], perm=[0, 1, 3, 2])
    if not split_attn:
        vg = b.node("Unsqueeze", [b.node("Concat", [past_v, v], axis=1), c["ax1"]])
        s = b.node("Add", [b.node("Mul", [b.node("MatMul", [qg, kt]), c["scale"]]), mask])
        att = b.node("MatMul", [b.node("Softmax", [s], axis=-1), vg])
        att = b.node("Reshape", [b.node("Transpose", [att], perm=[2, 0, 1, 3]), shape_att])
    o = b.rms(mm(att, "o"), gain("post_mixer_norm", 0.2), c["eps"])
    h1 = b.node("Add", [hidden, o])
    x = b.rms(h1, gain("pre_mlp_norm", 1.0), c["eps"])
    gu = mm(x, "gu")
    gate, up = b.node_multi("Split", [gu, b.const(f"l{i}_sgu", np.array([inter, inter], np.int64))], 2, axis=-1)
    a = b.node("Mul", [b.node("Mul", [gate, b.node("Sigmoid", [gate])]), up])
    mo = b.rms(mm(a, "d"), gain("post_mlp_norm", 0.2**1.5), c["eps"])
    return b.node("Add", [h1, mo]), k, v


def build_block(m, layers, out_path, cache_len, rows, terms=1, qdir=None, fuse_terms=False, head_terms=0, kt_cache=False, split_attn=False,
                block_mask=False):
    layers = list(layers)
    b = P._Builder()
    c = P._common(b, m)
    rope_cs = {}
    for full in (False, True):
        cos, sin = P._rope_tables(m, full, MAX_POS)
        rope_cs[full] = tuple(
            b.node("Unsqueeze", [b.node("Gather", [b.const(f"{n}_tab_{int(full)}", t), "position_ids"], axis=0), c["ax1"]])
            for n, t in (("cos", cos), ("sin", sin)))  # [rows, 1, hd]
    nkv, hd, H = m.nkv, m.hd, m.H
    inputs = [
        h.make_tensor_value_info("hidden", T.FLOAT, [rows, H]),
        h.make_tensor_value_info("position_ids", T.INT64, [rows]),
        h.make_tensor_value_info("attn_mask", T.FLOAT, [rows, cache_len + rows]),
        h.make_tensor_value_info("wsel", T.FLOAT, [cache_len, rows]),
        h.make_tensor_value_info("wmask", T.FLOAT, [cache_len, 1]),
    ]
    keep_m = b.node("Sub", [b.const("one_c", np.array(1.0, np.float32)), "wmask"])
    keep_t, wsel_t = (b.node("Transpose", [x], perm=[1, 0]) for x in (keep_m, "wsel")) if kt_cache else (None, None)
    outputs = []
    hidden = "hidden"
    for i in layers:
        pk, pv = f"past_k_{i}", f"past_v_{i}"
        kshape = [nkv, hd, cache_len] if kt_cache else [nkv, cache_len, hd]
        for n, s in ((pk, kshape), (pv, [nkv, cache_len, hd])):
            inputs.append(h.make_tensor_value_info(n, T.FLOAT, s))
        hidden, k, v = layer_body(b, m, c, i, hidden, rope_cs, pk, pv, "attn_mask", rows, terms, qdir, fuse_terms, kt_cache, split_attn,
                                  cache_len, block_mask)
        for past, new, s, t in ((pk, k, kshape, kt_cache), (pv, v, [nkv, cache_len, hd], False)):
            kept = b.node("Mul", [past, keep_t if t else keep_m])
            written = b.node("MatMul", [new, wsel_t] if t else ["wsel", new])
            b.nodes.append(h.make_node("Add", [kept, written], [f"next_{past}"]))
            outputs.append(h.make_tensor_value_info(f"next_{past}", T.FLOAT, s))
    if head_terms:
        # the final norm, the LM head as group-int4 terms and each row's greedy choice: output 0 is the token ids (as float,
        # exact below 2^24) instead of the hidden state, so a pass returns 4 bytes a row and the host runs no head
        x = b.rms(hidden, b.const("final_gain", (1.0 + m.w("model.norm.weight")).astype(np.float32)), c["eps"])
        W = np.ascontiguousarray(m.w("lm_head.weight").T, dtype=np.float32)  # [H, V]
        lg = None
        for t in range(head_terms):
            q, s = quant_g128(W)
            W = W - dequant_g128(q, s)
            pr = b.node("MatMul", [x, P._qconst4_grouped(b, f"head_t{t}", q, s)])
            lg = pr if lg is None else b.node("Add", [lg, pr])
        # argmax in two levels: the max of each 128-logit block, the block holding the largest, then the argmax inside it
        # (the same first index as one ArgMax). The fork compiles a single ArgMax over 107520 logits to scalar-like
        # reductions (35 ms a pass on the Q8B); this is 0.25 ms.
        V, Bk = W.shape[1], 128
        assert V % Bk == 0
        lg3 = b.node("Reshape", [lg, b.const("am_s3", np.array([rows, V // Bk, Bk], np.int64))])
        blk = b.node("ArgMax", [b.node("ReduceMax", [lg3], axes=[-1], keepdims=0)], axis=-1, keepdims=1)  # [rows, 1]
        bi = b.node("Expand", [b.node("Unsqueeze", [blk, b.const("am_ax2", np.array([2], np.int64))]),
                               b.const("am_e", np.array([rows, 1, Bk], np.int64))])
        j = b.node("ArgMax", [b.node("GatherElements", [lg3, bi], axis=1)], axis=-1, keepdims=0)  # [rows, 1]
        ids = b.node("Add", [b.node("Mul", [blk, b.const("am_b", np.array(Bk, np.int64))]), j])
        ids = b.node("Reshape", [ids, b.const("am_s1", np.array([rows], np.int64))])
        b.nodes.append(h.make_node("Cast", [ids], ["token_out"], to=T.FLOAT))
        outputs.insert(0, h.make_tensor_value_info("token_out", T.FLOAT, [rows]))
    else:
        b.nodes.append(h.make_node("Identity", [hidden], ["hidden_out"]))
        outputs.insert(0, h.make_tensor_value_info("hidden_out", T.FLOAT, [rows, H]))
    graph = h.make_graph(b.nodes, f"plamo3_q8b_{layers[0]}_{layers[-1]}", inputs, outputs, b.inits)
    proto = h.make_model(graph, opset_imports=[h.make_opsetid("", P.OPSET)])
    proto.ir_version = 9
    return P._save(proto, out_path, external=False)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("checkpoint")
    ap.add_argument("out")
    ap.add_argument("--chunk", type=int, default=8)
    ap.add_argument("--rows", type=int, default=32)
    ap.add_argument("--cache-len", type=int, default=256,
                    help="KV slots, a multiple of 128 (with --concat-attn: slots + rows, e.g. 248 + 8)")
    ap.add_argument("--layers", default=None)
    ap.add_argument("--terms", type=int, default=1)
    ap.add_argument("--qdir")
    ap.add_argument("--fuse-terms", action="store_true")
    ap.add_argument("--concat-attn", action="store_true",
                    help="attend over Concat(cache, block) with the K cache as [nkv, C, hd] (the earlier form)")
    ap.add_argument("--batch", action="store_true",
                    help="the block's own keys take the host's mask columns (run_q8b.py --batch: rows of several sequences)")
    ap.add_argument("--head", type=int, default=0, help="int4 terms of an LM head + ArgMax appended to the last program")
    a = ap.parse_args()
    m = R.Plamo3Reference.from_checkpoint(a.checkpoint)
    os.makedirs(a.out, exist_ok=True)
    lo, hi = (0, m.L - 1) if a.layers is None else map(int, a.layers.split("-"))
    for start in range(lo, hi + 1, a.chunk):
        end = min(start + a.chunk - 1, hi)
        path = os.path.join(a.out, f"chunk_{start:02d}_{end:02d}.onnx")
        build_block(m, range(start, end + 1), path, a.cache_len, a.rows, a.terms, a.qdir, a.fuse_terms,
                    a.head if end == m.L - 1 else 0, not a.concat_attn, not a.concat_attn, a.batch)
        print("chunk", start, end, path, f"{os.path.getsize(path) >> 20} MB", flush=True)
        m._cache.clear()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
