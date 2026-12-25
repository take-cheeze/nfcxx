#!/usr/bin/env python3
"""Export PLaMo 3 as row-block ONNX programs for a v68+ cDSP (Radxa Dragon Q8B) in the form ../qwen3/export_blocks.py found
fastest there: group-wise int4 matrices the tinygrad fork lowers to its threaded HMX int4 GEMM (ONNX_Q4_HMX=1), no column
splits, the q/k norm and RoPE on [rows, heads, hd] before the transpose to heads (vector code instead of scalar), KV caches
resident on the device (wsel / wmask write the block's rows), and optionally two int4 terms per matrix (the second
quantizes the first's residual), fused into one GEMM where the stacked K fits the kernel.

Inputs and outputs are those of plamo3_onnx.build_block(state=True), so run_phone_spec.py's block_inputs drives them.

  export_q8b.py CHECKPOINT OUT_DIR [--chunk 8] [--rows 32] [--cache-len 256] [--terms 1|2|0] [--fuse-terms] [--qdir GPTQ]
               [--head 1] [--split-scores | --concat-attn] [--batch] [--std [--scatter] [--nbits] [--draft-heads HEADS.npz]]

By default each layer writes the block's keys and values into the cache first and attends over the slots alone; attn_mask is
then [rows, C], the slots after the writes (run_q8b.py slot_mask). --split-scores and --concat-attn build the earlier forms,
whose attn_mask is [rows, C + rows] (run_q8b.py --block-mask).

The int4 weights of --std programs go to OUT/chunk_*.onnx.data as they are made, and the float32 weights are read a layer at a
time, so the export holds about one layer and the head (1.9 GB for all 24 layers in one program, not the whole program).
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
               block_mask=False, first=None, std=False):
    nh, nkv, hd, inter = m.nh, m.nkv, m.hd, m.I
    g = nh // nkv
    p = f"model.layers.layers.{i}."
    z = np.load(os.path.join(qdir, f"{i:02d}.npz")) if qdir else None

    def mm(x, key):
        B = np.ascontiguousarray(m.w(p + KEYS[key]).T, dtype=np.float32)  # [in, out]
        name = f"l{i}_w_{key}"
        if not terms:
            return b.node("MatMul", [x, b.const(name, B)])
        if std:
            assert terms == 1 and not fuse_terms, "--std: one int4 term"
            if z is not None:
                q, s = z[key + "_q"].T.astype(np.int8), z[key + "_s"].astype(np.float32)
            else:
                q, s = quant_g128(B)
            del B
            return std_mm(b, x, name, q, s)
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

    cos3, sin3 = rope_cs.get((i + 1) % m.pattern == 0, (None, None))

    def rope(x):
        if std:  # x [rows, heads, hd] -> RotaryEmbedding over [1, heads, rows, hd] -> [heads, rows, hd]
            nhx = c["nh_of"][x]
            x4 = b.node("Reshape", [b.node("Transpose", [x], perm=[1, 0, 2]), c[f"r4_{nhx}"]])
            y = b.node("RotaryEmbedding", [x4, *c["rope_half"][(i + 1) % m.pattern == 0], c["pos2"]], interleaved=0)
            return b.node("Reshape", [y, c[f"r3_{nhx}"]])
        x1 = b.node("Slice", [x, c["s0"], c["sh"], c["axl"]])
        x2 = b.node("Slice", [x, c["sh"], c["shd"], c["axl"]])
        rot = b.node("Concat", [b.node("Neg", [x2]), x1], axis=-1)
        return b.node("Add", [b.node("Mul", [x, cos3]), b.node("Mul", [rot, sin3])])

    q_dim, k_dim = nh * hd, nkv * hd
    shape_q = b.const(f"l{i}_rq", np.array([rows, nh, hd], np.int64))
    shape_kv = b.const(f"l{i}_rkv", np.array([rows, nkv, hd], np.int64))
    shape_qg = b.const(f"l{i}_rqg", np.array([nkv, g, rows, hd], np.int64))
    shape_att = b.const(f"l{i}_ratt", np.array([rows, q_dim], np.int64))
    rms = (lambda x, gn, eps: b.node("RMSNormalization", [x, gn], axis=-1, epsilon=1e-6)) if std else b.rms
    x = rms(hidden, gain("pre_mixer_norm", 1.0), c["eps"])
    qkv = mm(x, "qkv")
    q, k, v = b.node_multi("Split", [qkv, b.const(f"l{i}_sqkv", np.array([q_dim, k_dim, k_dim], np.int64))], 3, axis=-1)
    if std:
        def head(t, n, gn):
            t = b.node("RMSNormalization", [b.node("Reshape", [t, shape_q if n == nh else shape_kv]), gain(gn, 1.0)],
                       axis=-1, epsilon=1e-6)
            c["nh_of"][t] = n
            return rope(t)  # [heads, rows, hd]
        q, k = head(q, nh, "mixer.q_norm"), head(k, nkv, "mixer.k_norm")
    else:
      q = b.node("Transpose", [rope(rms_head(b, c, b.node("Reshape", [q, shape_q]), gain("mixer.q_norm", 1.0), hd))],
               perm=[1, 0, 2])
      k = b.node("Transpose", [rope(rms_head(b, c, b.node("Reshape", [k, shape_kv]), gain("mixer.k_norm", 1.0), hd))],
                 perm=[1, 0, 2])
    v = b.node("Transpose", [b.node("Reshape", [v, shape_kv])], perm=[1, 0, 2])
    qg = b.node("Reshape", [q, shape_qg])
    if first is not None:
        # the block's keys and values written into the cache first (as build_block writes the next cache), then one score
        # set over the C slots with first's slot mask: one max, sum and P @ V over 256 keys, no second score set for the
        # block's own keys (whose 32-partial reductions the fork rendered lane by lane: ~0.3 ms a layer)
        keep_m, keep_t, wsel_t, mask_s, scatter = first
        kt_n = b.node("Transpose", [k], perm=[0, 2, 1])  # [nkv, hd, rows]
        if scatter:  # only the block's rows written, in place (a padding row repeats the last real row's slot and values)
            idx_k, idx_v = scatter
            nk = b.node("ScatterElements", [past_k, idx_k, kt_n], axis=2)  # [nkv, hd, C]
            nv = b.node("ScatterElements", [past_v, idx_v, v], axis=1)  # [nkv, C, hd]
        else:
            wk, wv = b.node("MatMul", [kt_n, wsel_t]), b.node("MatMul", ["wsel", v])
            nk = b.node("Add", [b.node("Mul", [past_k, keep_t]), wk])  # [nkv, hd, C]
            nv = b.node("Add", [b.node("Mul", [past_v, keep_m]), wv])  # [nkv, C, hd]
        s = b.node("Add", [b.node("Mul", [b.node("MatMul", [qg, b.node("Unsqueeze", [nk, c["ax1"]])]), c["scale"]]), mask_s])
        if std:
            att = b.node("MatMul", [b.node("Softmax", [s], axis=-1), b.node("Unsqueeze", [nv, c["ax1"]])])
        else:
          e = b.node("Exp", [b.node("Sub", [s, b.node("ReduceMax", [s], axes=[-1], keepdims=1)])])
          att = b.node("Div", [b.node("MatMul", [e, b.node("Unsqueeze", [nv, c["ax1"]])]),
                               b.node("ReduceSum", [e, c["axl"]], keepdims=1)])
        att = b.node("Reshape", [b.node("Transpose", [att], perm=[2, 0, 1, 3]), shape_att])
        k, v = nk, nv
    elif split_attn:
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
    if not split_attn and first is None:
        vg = b.node("Unsqueeze", [b.node("Concat", [past_v, v], axis=1), c["ax1"]])
        s = b.node("Add", [b.node("Mul", [b.node("MatMul", [qg, kt]), c["scale"]]), mask])
        att = b.node("MatMul", [b.node("Softmax", [s], axis=-1), vg])
        att = b.node("Reshape", [b.node("Transpose", [att], perm=[2, 0, 1, 3]), shape_att])
    o = rms(mm(att, "o"), gain("post_mixer_norm", 0.2), c["eps"])
    h1 = b.node("Add", [hidden, o])
    x = rms(h1, gain("pre_mlp_norm", 1.0), c["eps"])
    gu = mm(x, "gu")
    gate, up = b.node_multi("Split", [gu, b.const(f"l{i}_sgu", np.array([inter, inter], np.int64))], 2, axis=-1)
    a = b.node("Mul", [b.node("Mul", [gate, b.node("Sigmoid", [gate])]), up])
    mo = rms(mm(a, "d"), gain("post_mlp_norm", 0.2**1.5), c["eps"])
    return b.node("Add", [h1, mo]), k, v


def rms_head(b, c, x, gain, n):
    """b.rms over a head (n = hd) with the 1 / n scale and eps applied before the sum: sqrt(sum(x^2 / n + eps / n)). The
    reduction's second stage then ends in the sum alone (one op after it), which the fork keeps as 32 x 32 transpose blocks;
    with the mean's scale and eps after it, both stages of the q and k norms rendered lane by lane (~0.13 ms a layer)."""
    sq = b.node("Add", [b.node("Mul", [b.node("Mul", [x, x]), c["inv_hd"]]), c["eps_hd"]])
    r = b.node("Sqrt", [b.node("ReduceSum", [sq, c["axl"]], keepdims=1)])
    return b.node("Mul", [b.node("Div", [x, r]), gain])


def ext_init(b, name, dtype, dims, data):
    """An initializer whose bytes go straight to b.ext (the program's external data file, open for writing) instead of into the
    model proto: the weights are then never all in memory at once"""
    f, location = b.ext
    off = -f.tell() % 4096 + f.tell()
    f.seek(off)
    f.write(data)
    t = T(name=name, data_type=dtype, dims=dims, data_location=T.EXTERNAL)
    for k, v in (("location", location), ("offset", str(off)), ("length", str(len(data)))):
        t.external_data.add(key=k, value=v)
    b.inits.append(t)
    return name


def std_mm(b, x, name, q, s):
    """x @ (q [K, N] codes in [-8, 7], s [K / 128, N] scales). By default a standard blockwise int4 DequantizeLinear (axis 0,
    block_size 128) and a MatMul, which onnxsim.fuse_dequantize_matmul_nbits turns into com.microsoft::MatMulNBits; with b.nbits
    the MatMulNBits itself (B [N, K / 128, 64] codes + 8, low nibble first, scales [N * K / 128]), as that fusion writes it"""
    K, N = q.shape
    if b.nbits:
        u = (q.T.astype(np.int16) + 8).astype(np.uint8)  # [N, K]
        ext_init(b, name + "_nbits", T.UINT8, [N, K // 128, 64], (u[:, 0::2] | (u[:, 1::2] << 4)).tobytes())
        ext_init(b, name + "_nbits_scales", T.FLOAT, [N * (K // 128)], np.ascontiguousarray(s.T, np.float32).tobytes())
        return b.node("MatMulNBits", [x, name + "_nbits", name + "_nbits_scales"], domain="com.microsoft", K=K, N=N, bits=4,
                      block_size=128)
    u = (q.astype(np.int8).reshape(-1) & 15).astype(np.uint8)  # INT4: element 2i in the low nibble of byte i
    ext_init(b, name + "_q", T.INT4, [K, N], (u[0::2] | (u[1::2] << 4)).tobytes())
    sc = ext_init(b, name + "_s", T.FLOAT, list(s.shape), np.ascontiguousarray(s, np.float32).tobytes())
    return b.node("MatMul", [x, b.node("DequantizeLinear", [name + "_q", sc], axis=0, block_size=128)])


def quant_cols(W, cols=8192):
    """quant_g128 over blocks of columns (each column's groups are its own), so the temporaries stay a block's size"""
    qs, ss = zip(*(quant_g128(np.ascontiguousarray(W[:, j:j + cols])) for j in range(0, W.shape[1], cols)))
    return np.concatenate(qs, axis=1), np.concatenate(ss, axis=1)


DRAFT_TOPK = 4  # the candidates a row the draft tree (run_q8b.py DRAFT_TREE) takes its nodes from


def load_draft_heads(path, n):
    """The first n Medusa heads of tools/npu-zenpu/plamo3/medusa_train.py's output: W [K, blocks, H, H] (torch's [out, in]),
    b [K, blocks, H]; one block a head is saved without that axis. Heads trained with --cond add
    table [V, R], C [K, H, R] (--chain: [K, K, H, R]) and vocab, token ids"""
    z = np.load(path)
    W, bias = z["W"], z["b"]
    if W.ndim == 3:
        W, bias = W[:, None], bias[:, None]
    assert 1 <= n <= len(W), f"{path} has {len(W)} draft heads, not {n}"
    if "table" not in z:
        return W[:n], bias[:n]
    C = z["C"][:n, :n] if z["C"].ndim == 4 else z["C"][:n]
    return W[:n], bias[:n], z["table"], C, z["vocab"]


def quant_rows(E):
    """a table of row vectors as int8 with a scale a row (loop_inputs' embedding, the draft heads' token table)"""
    sc = np.abs(E).max(axis=1) / 127.0
    sc[sc == 0] = 1.0
    return np.clip(np.round(E / sc[:, None]), -127, 127).astype(np.int8), sc.astype(np.float32)


def cond_drafts(b, x, chosen, topk, head, W, bias, table, C, vocab=None):
    """Draft heads that also see the token each row chose (medusa_train.py --cond) -> their rows of token_out, [K * rows, topk].
    `chosen` [rows] picks its row of `table` [V, R]; head k's first block is y += silu(y @ W^T + table[chosen] @ C^T + b). With
    C [K, K, H, R] (--chain), head k also takes the table's rows of the best guesses of the heads before it, one after another.
    The heads start after the rows' own logits, so they take sweeps of the LM head of their own, over the columns `vocab`
    alone (the tokens translations use most): head = its (codes, scales). vocab's ids come back through a Gather"""
    q, s = quant_rows(table.astype(np.float32))
    tab = b.node("DequantizeLinear", [b.const("draft_table_q", q), b.const("draft_table_s", s)], axis=0)
    chain = C.ndim == 4
    ids_t = b.const("draft_vocab", vocab.astype(np.float32))
    names = []

    def logits(y):
        if not names:
            z = std_mm(b, y, "draft_head", *head)
            names.extend(["draft_head_nbits", "draft_head_nbits_scales"])
            return z
        return b.node("MatMulNBits", [y, *names], domain="com.microsoft", K=y_len, N=len(vocab), bits=4, block_size=128)

    y_len = W.shape[-1]
    real = lambda i: b.node("Gather", [ids_t, i], axis=0)  # noqa: E731
    known, ys, outs = [b.node("Gather", [tab, chosen], axis=0)], [], []
    for k in range(len(W)):
        y = x
        for j in range(W.shape[1]):
            t = std_mm(b, y, f"draft{k}_{j}", *quant_g128(np.ascontiguousarray(W[k, j].T, np.float32)))
            for i, c in enumerate(known if j == 0 else []):
                m = C[k, i] if chain else C[k]
                t = b.node("Add", [t, std_mm(b, c, f"draft{k}_c{i}", *quant_g128(np.ascontiguousarray(m.T, np.float32)))])
            t = b.node("Add", [t, b.const(f"draft{k}_{j}_b", bias[k, j].astype(np.float32))])
            y = b.node("Add", [y, b.node("Mul", [t, b.node("Sigmoid", [t])])])
        ys.append(y)
        if chain:
            lg = logits(y)
            outs.append(real(topk(lg)))
            if k + 1 < len(W):
                best = b.node("Cast", [real(b.node("ArgMax", [lg], axis=-1, keepdims=0))], to=T.INT64)
                known.append(b.node("Gather", [tab, best], axis=0))
    if not chain:
        outs = [real(topk(logits(b.node("Concat", ys, axis=0) if len(ys) > 1 else ys[0])))]
    return outs


def draft_rows(b, x, W, bias):
    """x [rows, H] (the final norm's output) -> [rows * (1 + K), H]: x, then draft head k's guess rows, y = x, and for each
    of its blocks y += silu(y @ W^T + b). They all go through one sweep of the LM head's weights, whose time the weights set"""
    parts = [x]
    for k in range(len(W)):
        y = x
        for j in range(W.shape[1]):
            q, s = quant_g128(np.ascontiguousarray(W[k, j].T, np.float32))
            t = b.node("Add", [std_mm(b, y, f"draft{k}_{j}", q, s), b.const(f"draft{k}_{j}_b", bias[k, j].astype(np.float32))])
            y = b.node("Add", [y, b.node("Mul", [t, b.node("Sigmoid", [t])])])
        parts.append(y)
    return b.node("Concat", parts, axis=0)


def loop_inputs(b, m, rows, cache_len):
    """--loop: the pass's inputs made on the device from token ids and positions, so a program can run several decode steps
    per call (its next_tokens / next_position_ids outputs feed tokens / position_ids as recurrent state). One sequence: slot =
    position (span = the whole cache); a padding row has position -1 (writes nothing, attends to nothing). The embedding table
    is int8 with a scale per row (standard DequantizeLinear, axis 0), gathered by the token ids."""
    pos_f = b.loop_pos_f
    slots = b.const("loop_slots", np.arange(cache_len, dtype=np.float32))
    ax0, ax1 = b.const("loop_ax0", np.array([0], np.int64)), b.const("loop_ax1", np.array([1], np.int64))
    eq = b.node("Equal", [b.node("Unsqueeze", [slots, ax1]), b.node("Unsqueeze", [pos_f, ax0])])  # [C, rows]
    b.nodes.append(h.make_node("Cast", [eq], ["wsel"], to=T.FLOAT))
    b.nodes.append(h.make_node("ReduceMax", ["wsel", ax1], ["wmask"], keepdims=1))  # [C, 1]
    seen = b.node("LessOrEqual", [b.node("Unsqueeze", [slots, ax0]), b.node("Unsqueeze", [pos_f, ax1])])  # [rows, C]
    b.nodes.append(h.make_node("Where", [seen, b.const("loop_zero", np.array(0.0, np.float32)),
                                         b.const("loop_neg", np.array(-1e9, np.float32))], ["attn_mask"]))
    E = m.w("model.embed_tokens.weight").astype(np.float32)
    q, sc = quant_rows(E)
    emb = b.node("DequantizeLinear", [b.const("embed_q", q), b.const("embed_s", sc)], axis=0)
    b.nodes.append(h.make_node("Gather", [emb, b.node("Cast", ["tokens"], to=T.INT64)], ["hidden"], axis=0))


def loop_outputs(b, rows):
    """--loop: row 0's next token and position (the other rows keep theirs: padding)"""
    row0 = b.const("loop_row0", (np.arange(rows) == 0).astype(np.float32))
    nt = b.node("Add", ["tokens", b.node("Mul", [row0, b.node("Sub", ["token_out", "tokens"])])])
    valid = b.node("Cast", [b.node("GreaterOrEqual", [b.loop_pos_f, b.const("loop_zero_p", np.array(0.0, np.float32))])], to=T.FLOAT)
    npos = b.node("Add", [b.loop_pos_f, b.node("Mul", [row0, valid])])
    b.nodes.append(h.make_node("Identity", [nt], ["next_tokens"]))
    b.nodes.append(h.make_node("Cast", [npos], ["next_position_ids"], to=T.INT64))
    return [h.make_tensor_value_info("next_tokens", T.FLOAT, [rows]),
            h.make_tensor_value_info("next_position_ids", T.INT64, [rows])]


def build_block(m, layers, out_path, cache_len, rows, terms=1, qdir=None, fuse_terms=False, head_terms=0, kt_cache=False, split_attn=False,
                block_mask=False, write_first=False, std=False, loop=False, scatter=False, nbits=False, drafts=None):
    assert not std or write_first, "--std: the write-first form"
    assert not loop or (std and head_terms and layers[0] == 0), "--loop: --std, every layer and the head in one program"
    assert not scatter or (std and not loop), "--scatter: --std, without --loop"
    assert not nbits or std, "--nbits: --std"
    assert drafts is None or (std and head_terms == 1 and not loop), "--draft-heads: --std and --head 1, without --loop"
    layers = list(layers)
    b = P._Builder()
    # the int4 weights go to OUT.data as they are made (std_mm): the program is then never all in memory
    b.nbits, data_path = nbits, out_path + ".data"
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    b.ext = (open(data_path, "wb"), os.path.basename(data_path))
    c = P._common(b, m)
    if std:
        # RotaryEmbedding (opset 23): cos / sin caches [MAX_POS, hd / 2] (the tables' halves are equal) and position_ids [1, rows]
        c["rope_half"] = {full: tuple(b.const(f"{n}_half_{int(full)}", t[:, : m.hd // 2])
                                      for n, t in zip(("cos", "sin"), P._rope_tables(m, full, MAX_POS)))
                          for full in (False, True)}
        rope_pos = "position_ids"
        if loop:  # a padding row's position -1 (no write, no keys) is clamped to 0 for the rotation, whose output it ignores
            b.loop_pos_f = b.node("Cast", ["position_ids"], to=T.FLOAT)
            rope_pos = b.node("Cast", [b.node("Max", [b.loop_pos_f, b.const("loop_zero_r", np.array(0.0, np.float32))])], to=T.INT64)
        c["pos2"] = b.node("Unsqueeze", [rope_pos, b.const("ax0", np.array([0], np.int64))])
        c["nh_of"] = {}
        for n in {m.nh, m.nkv}:
            c[f"r4_{n}"] = b.const(f"r4_{n}", np.array([1, n, rows, m.hd], np.int64))
            c[f"r3_{n}"] = b.const(f"r3_{n}", np.array([n, rows, m.hd], np.int64))
    rope_cs = {}
    for full in ((False, True) if not std else ()):
        cos, sin = P._rope_tables(m, full, MAX_POS)
        rope_cs[full] = tuple(
            b.node("Unsqueeze", [b.node("Gather", [b.const(f"{n}_tab_{int(full)}", t), "position_ids"], axis=0), c["ax1"]])
            for n, t in (("cos", cos), ("sin", sin)))  # [rows, 1, hd]
    nkv, hd, H = m.nkv, m.hd, m.H
    if loop:
        loop_inputs(b, m, rows, cache_len)
    inputs = [] if loop else [
        h.make_tensor_value_info("hidden", T.FLOAT, [rows, H]),
        h.make_tensor_value_info("position_ids", T.INT64, [rows]),
        # (write_first: the mask over the C slots after this pass's writes -- run_q8b.py slot_mask -- instead of the cache's
        # slots before them and the block's rows)
        h.make_tensor_value_info("attn_mask", T.FLOAT, [rows, cache_len if write_first else cache_len + rows]),
    ] + ([h.make_tensor_value_info("wslot", T.INT64, [rows])] if scatter else [
        h.make_tensor_value_info("wsel", T.FLOAT, [cache_len, rows]),
        h.make_tensor_value_info("wmask", T.FLOAT, [cache_len, 1]),
    ])
    if loop:
        inputs = [h.make_tensor_value_info("tokens", T.FLOAT, [rows]), h.make_tensor_value_info("position_ids", T.INT64, [rows])]
    if scatter:  # each row's cache slot as ScatterElements indices: [nkv, hd, rows] for K, [nkv, rows, hd] for V
        keep_m = keep_t = wsel_t = None
        sc = tuple(b.node("Expand", [b.node("Reshape", ["wslot", b.const(f"wslot_r{n}", np.array(r, np.int64))]),
                                     b.const(f"wslot_e{n}", np.array(e, np.int64))])
                   for n, r, e in (("k", [1, 1, rows], [nkv, hd, rows]), ("v", [1, rows, 1], [nkv, rows, hd])))
    else:
        sc = None
        keep_m = b.node("Sub", [b.const("one_c", np.array(1.0, np.float32)), "wmask"])
        keep_t, wsel_t = (b.node("Transpose", [x], perm=[1, 0]) for x in (keep_m, "wsel")) if kt_cache else (None, None)
    c["inv_hd"] = b.const("inv_hd", np.array(1.0 / hd, np.float32))
    c["eps_hd"] = b.const("eps_hd", np.array(1e-6 / hd, np.float32))  # (_common eps / hd)
    first = (keep_m, keep_t, wsel_t, "attn_mask", sc) if write_first else None
    outputs = []
    hidden = "hidden"
    for i in layers:
        pk, pv = f"past_k_{i}", f"past_v_{i}"
        kshape = [nkv, hd, cache_len] if kt_cache else [nkv, cache_len, hd]
        for n, s in ((pk, kshape), (pv, [nkv, cache_len, hd])):
            inputs.append(h.make_tensor_value_info(n, T.FLOAT, s))
        hidden, k, v = layer_body(b, m, c, i, hidden, rope_cs, pk, pv, "attn_mask", rows, terms, qdir, fuse_terms, kt_cache, split_attn,
                                  cache_len, block_mask, first, std)
        m._cache.clear()  # the layer's float32 weights (~0.3 GB) are not read again
        for past, new, s, t in ((pk, k, kshape, kt_cache), (pv, v, [nkv, cache_len, hd], False)):
            if first is not None:  # layer_body wrote the cache already
                b.nodes.append(h.make_node("Identity", [new], [f"next_{past}"]))
                outputs.append(h.make_tensor_value_info(f"next_{past}", T.FLOAT, s))
                continue
            kept = b.node("Mul", [past, keep_t if t else keep_m])
            written = b.node("MatMul", [new, wsel_t] if t else ["wsel", new])
            b.nodes.append(h.make_node("Add", [kept, written], [f"next_{past}"]))
            outputs.append(h.make_tensor_value_info(f"next_{past}", T.FLOAT, s))
    if head_terms:
        # the final norm, the LM head as group-int4 terms and each row's greedy choice: output 0 is the token ids (as float,
        # exact below 2^24) instead of the hidden state, so a pass returns 4 bytes a row and the host runs no head
        fg = b.const("final_gain", (1.0 + m.w("model.norm.weight")).astype(np.float32))
        x = b.node("RMSNormalization", [hidden, fg], axis=-1, epsilon=1e-6) if std else b.rms(hidden, fg, c["eps"])
        cond = drafts is not None and len(drafts) == 5
        assert not cond or b.nbits, "draft heads that see the chosen token need --nbits (sweeps over one copy of the short LM head)"
        if drafts is not None and not cond:
            x = draft_rows(b, x, *drafts)
        W = m.src.f32("lm_head.weight").T  # [H, V] (a view: not kept in m's cache)
        V = W.shape[1]
        lg = None
        for t in range(head_terms):
            q, s = quant_cols(W) if t == 0 else quant_g128(W)
            if t + 1 < head_terms:
                W = W - dequant_g128(q, s)
            pr = std_mm(b, x, f"head_t{t}", q, s) if std else b.node("MatMul", [x, P._qconst4_grouped(b, f"head_t{t}", q, s)])
            lg = pr if lg is None else b.node("Add", [lg, pr])
            if cond:
                short = q[:, drafts[4]], s[:, drafts[4]]
            del q, s
        del W
        if cond:
            # the rows' own best tokens, then the draft heads' (each a row's DRAFT_TOPK), as below
            tk = b.const("topk_k", np.array([DRAFT_TOPK], np.int64))
            topk = lambda t: b.node_multi("TopK", [t, tk], 2, axis=-1)[1]  # noqa: E731
            own = b.node("Cast", [topk(lg)], to=T.FLOAT)
            outs = cond_drafts(b, x, b.node("ArgMax", [lg], axis=-1, keepdims=0), topk, short, *drafts)
            b.nodes.append(h.make_node("Concat", [own, *outs], ["token_out"], axis=0))
        elif drafts is not None:
            # each row's DRAFT_TOPK best tokens: the pass's own rows (whose first is the greedy token), then each draft head's
            _, ids = b.node_multi("TopK", [lg, b.const("topk_k", np.array([DRAFT_TOPK], np.int64))], 2, axis=-1)
        elif std:  # one ArgMax: nfcxx's kernel does the blocks itself
            ids = b.node("ArgMax", [lg], axis=-1, keepdims=0)
        else:
            # argmax in two levels: the max of each 128-logit block, the block holding the largest, then the argmax inside it
            # (the same first index as one ArgMax). The fork compiles a single ArgMax over 107520 logits to scalar-like
            # reductions (35 ms a pass on the Q8B); this is 0.25 ms.
            Bk = 128
            assert V % Bk == 0
            lg3 = b.node("Reshape", [lg, b.const("am_s3", np.array([rows, V // Bk, Bk], np.int64))])
            blk = b.node("ArgMax", [b.node("ReduceMax", [lg3], axes=[-1], keepdims=0)], axis=-1, keepdims=1)  # [rows, 1]
            bi = b.node("Expand", [b.node("Unsqueeze", [blk, b.const("am_ax2", np.array([2], np.int64))]),
                                   b.const("am_e", np.array([rows, 1, Bk], np.int64))])
            j = b.node("ArgMax", [b.node("GatherElements", [lg3, bi], axis=1)], axis=-1, keepdims=0)  # [rows, 1]
            ids = b.node("Add", [b.node("Mul", [blk, b.const("am_b", np.array(Bk, np.int64))]), j])
            ids = b.node("Reshape", [ids, b.const("am_s1", np.array([rows], np.int64))])
        if not cond:
            b.nodes.append(h.make_node("Cast", [ids], ["token_out"], to=T.FLOAT))
        shape = [rows] if drafts is None else [rows * (1 + len(drafts[0])), DRAFT_TOPK]
        outputs.insert(0, h.make_tensor_value_info("token_out", T.FLOAT, shape))
        if loop:
            outputs += loop_outputs(b, rows)
    else:
        b.nodes.append(h.make_node("Identity", [hidden], ["hidden_out"]))
        outputs.insert(0, h.make_tensor_value_info("hidden_out", T.FLOAT, [rows, H]))
    b.ext[0].close()
    graph = h.make_graph(b.nodes, f"plamo3_q8b_{layers[0]}_{layers[-1]}", inputs, outputs, b.inits)
    b.inits.clear()
    opsets = [h.make_opsetid("", 23 if std else P.OPSET)] + ([h.make_opsetid("com.microsoft", 1)] if nbits else [])
    proto = h.make_model(graph, opset_imports=opsets)
    proto.ir_version = 9
    del graph
    if os.path.getsize(data_path) == 0:
        os.remove(data_path)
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
    ap.add_argument("--split-scores", action="store_true",
                    help="the cache and the block's own keys as two score sets (the earlier form): by default the block is "
                         "written into the cache first and attended there")
    ap.add_argument("--batch", action="store_true",
                    help="with --split-scores: the block's own keys take the host's mask columns (run_q8b.py --batch: rows of "
                         "several sequences). The default form needs no flag: its mask is the host's")
    ap.add_argument("--head", type=int, default=0, help="int4 terms of an LM head + ArgMax appended to the last program")
    ap.add_argument("--loop", action="store_true",
                    help="with --std and one chunk of every layer and --head: token ids and positions in, the embedding, masks and "
                         "cache selectors made on the device, next token and position out (several decode steps per call)")
    ap.add_argument("--std", action="store_true",
                    help="standard ONNX ops for nfcxx (compile_nfcxx.rb, after onnxsim.fuse_dequantize_matmul_nbits): int4 "
                         "DequantizeLinear, RMSNormalization, RotaryEmbedding, Softmax and one ArgMax (opset 23)")
    ap.add_argument("--scatter", action="store_true",
                    help="with --std: wslot (each row's cache slot, int64 [rows]) instead of wsel / wmask, and the rows written "
                         "with ScatterElements in place of rewriting the whole cache (run_q8b.py --scatter)")
    ap.add_argument("--nbits", action="store_true",
                    help="with --std: the int4 matrices as com.microsoft::MatMulNBits, as onnxsim.fuse_dequantize_matmul_nbits "
                         "writes them, so compile_nfcxx.rb takes the export as it is (no fusion step)")
    ap.add_argument("--draft-heads", metavar="HEADS.npz",
                    help="with --std --head 1: Medusa draft heads (tools/npu-zenpu/plamo3/medusa_train.py) run with the LM head; "
                         "token_out is then each row's and each draft head's 4 best tokens (run_q8b.py --draft-tree)")
    ap.add_argument("--draft-k", type=int, default=2, help="how many of the draft heads (rows * (1 + k) <= 32)")
    a = ap.parse_args()
    assert not a.draft_heads or a.rows * (1 + a.draft_k) <= 32, "rows * (1 + draft heads) must fit the int4 GEMM's 32 rows"
    m = R.Plamo3Reference.from_checkpoint(a.checkpoint)
    os.makedirs(a.out, exist_ok=True)
    lo, hi = (0, m.L - 1) if a.layers is None else map(int, a.layers.split("-"))
    for start in range(lo, hi + 1, a.chunk):
        end = min(start + a.chunk - 1, hi)
        path = os.path.join(a.out, f"chunk_{start:02d}_{end:02d}.onnx")
        build_block(m, range(start, end + 1), path, a.cache_len, a.rows, a.terms, a.qdir, a.fuse_terms,
                    a.head if end == m.L - 1 else 0, not a.concat_attn, not a.concat_attn, a.batch,
                    not a.concat_attn and not a.split_scores, a.std, a.loop, a.scatter, a.nbits,
                    load_draft_heads(a.draft_heads, a.draft_k) if a.draft_heads and end == m.L - 1 else None)
        data = path + ".data"
        size = os.path.getsize(path) + (os.path.getsize(data) if os.path.exists(data) else 0)
        print("chunk", start, end, path, f"{size >> 20} MB", flush=True)
        m._cache.clear()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
