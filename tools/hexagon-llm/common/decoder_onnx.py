#!/usr/bin/env python3
"""Export a Llama-style decoder (whatever llm_reference.Model reads: pre-norm layers of attention and SiLU MLP, with or
without q / k norms and biases; Qwen3, Llama, ...) as row-block programs of standard ONNX ops for ../common/compile_nfcxx.rb.
The sizes and the optional parts come from the checkpoint.

  decoder_onnx.py CHECKPOINT OUT_DIR [--chunk 28] [--rows 32] [--cache-len 256] [--layers 0-27] [--terms 1|2] [--head 0|1|2]

The form is ../plamo3/export_q8b.py's --std --scatter --nbits: a pass takes `rows` tokens of any sequences,
  hidden [rows, H], position_ids int64 [rows], attn_mask [rows, C] (the slots after the pass's writes), wslot int64 [rows]
  (each row's cache slot), past_k_i [kv heads, hd, C], past_v_i [kv heads, C, hd]
and returns hidden_out [rows, H], or with --head token_out [rows] (the final norm, the LM head and the greedy choice), and the
next_past_* caches. A matrix is a sum of `terms` com.microsoft::MatMulNBits (int4, 128 inputs a scale), each quantizing what
the ones before it left; --head N is the LM head's number of terms.
"""

import argparse
import math
import os
import sys

import numpy as np
from onnx import TensorProto as T
from onnx import helper as h

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "qwen3"), os.path.join(HERE, "..", "plamo3")]

import llm_reference as R  # noqa: E402
import plamo3_onnx as P  # noqa: E402
from export_blocks import dequant_g128, quant_g128  # noqa: E402
from export_q8b import std_mm  # noqa: E402

MAX_POS = 4096


def linear(b, x, name, W, terms, bias=None, cols=8192):
    """x @ W.T + bias for a weight [out, in], as `terms` int4 products"""
    qs = [([], []) for _ in range(terms)]
    for j in range(0, W.shape[0], cols):  # a block of outputs at a time: a large LM head's float32 temporaries stay small
        B = np.ascontiguousarray(W[j:j + cols].T, np.float32)
        for q_, s_ in qs:
            q, s = quant_g128(B)
            B = B - dequant_g128(q, s)
            q_.append(q)
            s_.append(s)
    y = None
    for t, (q, s) in enumerate(qs):
        p = std_mm(b, x, f"{name}_t{t}", np.concatenate(q, axis=1), np.concatenate(s, axis=1))
        y = p if y is None else b.node("Add", [y, p])
    return y if bias is None else b.node("Add", [y, b.const(name + "_b", bias.astype(np.float32))])


def layer(b, m, i, hidden, rope, rows, cache_len, terms):
    """Layer i over the pass's rows; the caches are written first and attended to over all their slots. -> hidden"""
    nh, nkv, hd = m.nh, m.nkv, m.hd
    w = m.layer_weights(i)
    lin = lambda x, k: linear(b, x, f"l{i}_{k}", w[k], terms, w.get(k + "b"))  # noqa: E731
    rms = lambda x, k: b.node("RMSNormalization", [x, b.const(f"l{i}_{k}", w[k].astype(np.float32))], axis=-1,  # noqa: E731
                              epsilon=float(m.eps))
    shape = lambda *d: b.const("shape_" + "_".join(map(str, d)), np.array(d, np.int64))  # noqa: E731
    x = rms(hidden, "n1")

    def heads(k, n, norm=None, rotate=True):  # [rows, n * hd] -> [n, rows, hd]
        y = b.node("Reshape", [lin(x, k), shape(rows, n, hd)])
        if norm and w[norm] is not None:
            y = rms(y, norm)
        y = b.node("Transpose", [y], perm=[1, 0, 2])
        if rotate:
            y = b.node("RotaryEmbedding", [b.node("Reshape", [y, shape(1, n, rows, hd)]), *rope["tables"], rope["pos"]], interleaved=0)
            y = b.node("Reshape", [y, shape(n, rows, hd)])
        return y

    q, k, v = heads("q", nh, "qn"), heads("k", nkv, "kn"), heads("v", nkv, rotate=False)
    for x_, new, name, ax in ((f"past_k_{i}", b.node("Transpose", [k], perm=[0, 2, 1]), "k", 2), (f"past_v_{i}", v, "v", 1)):
        b.nodes.append(h.make_node("ScatterElements", [x_, rope["slots"][name], new], [f"next_{x_}"], axis=ax))
    one = b.const("axis_1", np.array([1], np.int64))
    s = b.node("MatMul", [b.node("Reshape", [q, shape(nkv, nh // nkv, rows, hd)]), b.node("Unsqueeze", [f"next_past_k_{i}", one])])
    s = b.node("Add", [b.node("Mul", [s, b.const("scale", np.array(1 / math.sqrt(hd), np.float32))]), "attn_mask"])
    a = b.node("MatMul", [b.node("Softmax", [s], axis=-1), b.node("Unsqueeze", [f"next_past_v_{i}", one])])
    a = b.node("Reshape", [b.node("Transpose", [a], perm=[2, 0, 1, 3]), shape(rows, nh * hd)])
    hidden = b.node("Add", [hidden, lin(a, "o")])
    x = rms(hidden, "n2")
    gate, up = lin(x, "gate"), lin(x, "up")
    y = b.node("Mul", [b.node("Mul", [gate, b.node("Sigmoid", [gate])]), up])
    return b.node("Add", [hidden, lin(y, "down")])


class Builder(P._Builder):
    """_Builder whose constants of one name are made once (shapes and scales the layers share)"""

    def const(self, name, value):
        if name not in self.__dict__.setdefault("made", {}):
            self.made[name] = super().const(name, value)
        return self.made[name]


def build(m, layers, path, cache_len, rows, terms=1, head=0):
    layers, b = list(layers), Builder()
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    b.nbits, b.ext = True, (open(path + ".data", "wb"), os.path.basename(path) + ".data")
    H, nkv, hd = m.H, m.nkv, m.hd
    cos, sin = (t[:, : hd // 2] for t in m.rope_cos_sin(np.arange(MAX_POS)))
    slot = lambda n, r, e: b.node("Expand", [b.node("Reshape", ["wslot", b.const(f"slot_r{n}", np.array(r, np.int64))]),  # noqa: E731
                                             b.const(f"slot_e{n}", np.array(e, np.int64))])
    rope = {"tables": (b.const("cos", cos), b.const("sin", sin)),
            "pos": b.node("Unsqueeze", ["position_ids", b.const("axis_0", np.array([0], np.int64))]),
            "slots": {"k": slot("k", [1, 1, rows], [nkv, hd, rows]), "v": slot("v", [1, rows, 1], [nkv, rows, hd])}}
    info = h.make_tensor_value_info
    inputs = [info("hidden", T.FLOAT, [rows, H]), info("position_ids", T.INT64, [rows]),
              info("attn_mask", T.FLOAT, [rows, cache_len]), info("wslot", T.INT64, [rows])]
    outputs, x = [], "hidden"
    for i in layers:
        x = layer(b, m, i, x, rope, rows, cache_len, terms)
        for n, s in ((f"past_k_{i}", [nkv, hd, cache_len]), (f"past_v_{i}", [nkv, cache_len, hd])):
            inputs.append(info(n, T.FLOAT, s))
            outputs.append(info("next_" + n, T.FLOAT, s))
    if head:
        x = b.node("RMSNormalization", [x, b.const("final_gain", m.weight("model.norm.weight").astype(np.float32))], axis=-1,
                   epsilon=float(m.eps))
        x = b.node("ArgMax", [linear(b, x, "head", m.weight(m._head), head)], axis=-1, keepdims=0)
        b.nodes.append(h.make_node("Cast", [x], ["token_out"], to=T.FLOAT))
        outputs.insert(0, info("token_out", T.FLOAT, [rows]))
    else:
        b.nodes.append(h.make_node("Identity", [x], ["hidden_out"]))
        outputs.insert(0, info("hidden_out", T.FLOAT, [rows, H]))
    b.ext[0].close()
    graph = h.make_graph(b.nodes, f"{m.model_type}_{layers[0]}_{layers[-1]}", inputs, outputs, b.inits)
    proto = h.make_model(graph, opset_imports=[h.make_opsetid("", 23), h.make_opsetid("com.microsoft", 1)])
    proto.ir_version = 10
    return P._save(proto, path, external=False)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("checkpoint")
    ap.add_argument("out")
    ap.add_argument("--chunk", type=int, default=0, help="layers a program, default all")
    ap.add_argument("--rows", type=int, default=32)
    ap.add_argument("--cache-len", type=int, default=256)
    ap.add_argument("--layers", help="first-last, default all")
    ap.add_argument("--terms", type=int, default=1)
    ap.add_argument("--head", type=int, default=0, help="the LM head's int4 terms in the last program; 0: the host runs it")
    a = ap.parse_args()
    m = R.Model.load(a.checkpoint, cache_bytes=0)
    lo, hi = (0, m.L - 1) if a.layers is None else map(int, a.layers.split("-"))
    step = a.chunk or hi - lo + 1
    for s in range(lo, hi + 1, step):
        e = min(s + step - 1, hi)
        path = os.path.join(a.out, f"chunk_{s:02d}_{e:02d}.onnx")
        build(m, range(s, e + 1), path, a.cache_len, a.rows, a.terms, a.head if e == m.L - 1 or (a.layers and e == hi) else 0)
        print(path, "%d MB" % (os.path.getsize(path + ".data") >> 20), flush=True)


if __name__ == "__main__":
    main()
