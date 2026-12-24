"""The two small models that keep the logits on the card (run_tree.py), next to a head with draft heads:

- ``out_argmax_<head>``: logits [rows * (1 + K), V] -> the best token of each row;
- ``out_top4_<head>``: K rows [1, V], one per draft head -> the 4 best tokens of each (not for a head without draft heads).

A pass would otherwise read 8 rows of 107520 floats over the card's PCIe 2.0 x2 link, then 2 more. Both are calibrated on
float logits of the calibration prompts (a range that clipped the largest logits would tie them).

    DRAFT_HEADS=HEADS.npz python pick.py [head_r8_d2_npu3]"""

import json
import os
import re
import sys

import numpy as np
import onnx
from onnx import TensorProto as T
from onnx import helper as h
from onnx import numpy_helper as nh

import common as K
import pulsar2_docker as PD

HEAD = sys.argv[1] if len(sys.argv) > 1 else "head_r8_d2_npu3"
HR, DK = (int((re.search(rf"_{x}(\d+)", HEAD) or [0, 0])[1]) for x in "rd")  # a head without draft heads: argmax only
B = os.path.join(K.WORK, "builds")
m = K.model()
V = m.c["vocab_size"]
W, b = K.draft_heads(os.environ["DRAFT_HEADS"], DK) if DK else ([], [])
Wl, gain = m.w("lm_head.weight").T, 1.0 + m.w("model.norm.weight")


def logits(hid):
    x = hid / np.sqrt((hid * hid).mean(-1, keepdims=True) + 1e-6) * gain
    rows = [x]
    for Wk, bk in zip(W, b):
        y = x
        for Wj, bj in zip(Wk, bk):
            u = y @ Wj.T + bj
            y = y + u / (1.0 + np.exp(-u))
        rows.append(y)
    return (np.concatenate(rows) @ Wl).astype(np.float32)


samples = []
for name in K.CALIB:
    hid = np.load(K.traj_path(name))[f"h_out{m.L - 1}"]
    for p in sorted({0, len(hid) // 2, max(0, len(hid) - HR)}):
        samples.append(logits(hid[np.minimum(np.arange(p, p + HR), len(hid) - 1)]))  # a prompt shorter than HR repeats its last row
print("logits range", min(s.min() for s in samples), max(s.max() for s in samples), flush=True)

i64 = lambda name, x: nh.from_array(np.array(x, np.int64), name)  # noqa: E731
rows = [f"row_{k}" for k in range(DK)]
graphs = {
    "argmax": (
        {"logits": ([HR * (1 + DK), V], samples)},
        [h.make_node("ArgMax", ["logits"], ["best"], axis=-1, keepdims=1)],
        [h.make_tensor_value_info("best", T.INT64, [HR * (1 + DK), 1])],
        [],
    ),
    "top4": (
        {r: ([1, V], [s[HR * (k + 1) + HR // 2][None] for s in samples]) for k, r in enumerate(rows)},
        [h.make_node("Concat", rows, ["x"], axis=0), h.make_node("TopK", ["x", "k"], ["vals", "best"], axis=-1, largest=1, sorted=1)],
        [h.make_tensor_value_info("vals", T.FLOAT, [DK, 4]), h.make_tensor_value_info("best", T.INT64, [DK, 4])],
        [i64("k", [4])],
    ),
}
for kind, (ins, nodes, outs, inits) in list(graphs.items())[: 2 if DK else 1]:
    name = f"{kind}_{HEAD}"
    g = h.make_graph(nodes, kind, [h.make_tensor_value_info(n, T.FLOAT, s) for n, (s, _) in ins.items()], outs, inits)
    proto = h.make_model(g, opset_imports=[h.make_opsetid("", 17)])
    proto.ir_version = 9
    for d in ("graphs", "config", f"calib_{name}"):
        os.makedirs(os.path.join(B, d), exist_ok=True)
    onnx.save(proto, os.path.join(B, "graphs", f"{name}.onnx"))
    ds = {}
    for n, (_, arrs) in ins.items():
        PD.make_numpy_calibration_tar(os.path.join(B, f"calib_{name}", f"{n}.tar"), arrs)
        ds[n] = f"./calib_{name}/{n}.tar"
    cfg = PD._llm_quant_config(ds, len(samples))
    cfg["npu_mode"] = "NPU3"
    cfg["quant"]["layer_configs"] = [{"op_types": ["ArgMax", "TopK", "Concat"], "data_type": "U16"}]
    json.dump(cfg, open(os.path.join(B, "config", f"{name}.json"), "w"), indent=1)
    r = PD.build(B, f"graphs/{name}.onnx", f"out_{name}", config_path=f"config/{name}.json", timeout=900,
                 image=os.environ.get("IMAGE", "pulsar2:7.0-lite"), memory="8g")  # fmt: skip
    print(name, "success", r.success, "max_cycle", r.max_cycle, (r.error or "")[-500:], flush=True)
