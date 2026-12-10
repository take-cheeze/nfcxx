"""An LM head with the frequent tokens' columns in int8 and the rest in int4 (GPTQ codes).

The int8 head halves int4's loss but costs 6.7 ms a pass against int4's 3.8. Most of what the model writes is a small
part of the vocabulary, so this head keeps those columns in int8 and the long tail in int4. Every token stays
reachable. The logits come out with the int8 tokens first: OUT/vocab_order.npy maps a logits index to a token id, and
Npu (plamo3_npu.py) loads it.

    python plamo3_head_mix.py ids CORPUS.jsonl... --out FREQ.npy   # token ids by how often the model writes them
    python plamo3_head_mix.py build CHECKPOINT OUT --gptq-head QDIR/head.npz --int8-ids FREQ.npy --top 16000
    python plamo3_npu.py head OUT --rows 32

CORPUS.jsonl: lines of {"ids": [...], "p": prompt length}, the model's own translations (medusa_train.py gen); only
the generated part counts. OUT is a build directory (layers, embed.npy, meta.json); build writes its head.onnx.
"""
import argparse
import collections
import json
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "..", "hexagon-llm", "common"))  # plamo3_onnx, plamo3_reference (shared)


def frequent_ids(paths):
    """Token ids by how often they appear in the generated part of each line, most frequent first."""
    cnt = collections.Counter()
    for p in paths:
        with open(p) as f:
            for line in f:
                d = json.loads(line)
                cnt.update(d["ids"][d["p"]:])
    return np.array([t for t, _ in cnt.most_common()], np.int64)


def build(checkpoint, out, gptq_head, int8_ids):
    import plamo3_npu as P
    import plamo3_onnx as X
    import plamo3_reference as R
    from onnx import TensorProto as T
    from onnx import helper as h

    model = R.Plamo3Reference.from_checkpoint(checkpoint)
    V = model.c["vocab_size"]
    hot = np.asarray(int8_ids, np.int64)
    cold = np.setdiff1d(np.arange(V), hot)
    b = X._Builder()
    c = X._common(b, model)
    x = b.rms("hidden", b.const("g_norm", 1.0 + model.w("model.norm.weight")), c["eps"])
    w8 = X._qconst(b, "lm_head8", np.ascontiguousarray(model.w("lm_head.weight")[hot].T))
    z = np.load(gptq_head)
    w4 = P.int4_dequantize(b, "lm_head4", np.ascontiguousarray(z["q"][cold].T), z["s"][:, cold])
    parts = [b.node("MatMul", [x, w8]), b.node("MatMul", [x, w4])]
    b.nodes.append(h.make_node("Concat", parts, ["logits"], axis=-1))
    graph = h.make_graph(b.nodes, "plamo3_head_mix", [h.make_tensor_value_info("hidden", T.FLOAT, [1, model.H])],
                         [h.make_tensor_value_info("logits", T.FLOAT, [1, V])], b.inits)
    proto = h.make_model(graph, opset_imports=[h.make_opsetid("", X.OPSET)])
    proto.ir_version = 9
    P.to_opset21(proto)
    for name in ("head.onnx", "head.onnx.data", "head.blob"):  # a build's head may be a link into another build
        if os.path.islink(os.path.join(out, name)):
            os.remove(os.path.join(out, name))
    X._save(proto, os.path.join(out, "head.onnx"), True)
    np.save(os.path.join(out, "vocab_order.npy"), np.concatenate([hot, cold]))
    print("head: %d int8 columns, %d int4" % (len(hot), len(cold)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    i = sub.add_parser("ids")
    i.add_argument("corpus", nargs="+")
    i.add_argument("--out", required=True)
    bd = sub.add_parser("build")
    bd.add_argument("checkpoint")
    bd.add_argument("out")
    bd.add_argument("--gptq-head", required=True)
    bd.add_argument("--int8-ids", required=True)
    bd.add_argument("--top", type=int, default=16000)
    a = ap.parse_args()
    if a.cmd == "ids":
        ids = frequent_ids(a.corpus)
        np.save(a.out, ids)
        print("%d token ids" % len(ids))
    else:
        build(a.checkpoint, a.out, a.gptq_head, np.load(a.int8_ids)[:a.top])


if __name__ == "__main__":
    main()
