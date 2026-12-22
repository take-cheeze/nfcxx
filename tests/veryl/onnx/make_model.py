# Writes a chain of QLinearMatMul (each with an optional Relu) and, computed by onnxruntime, the outputs it must give on
# random inputs.
#   make_model.py OUTDIR TRIALS M K XS XZ LAYER...      LAYER is N,WS,WZ,YS,YZ,relu|none
import sys
import numpy as np
import onnx
import onnxruntime
from onnx import TensorProto, helper

out = sys.argv[1]
trials, m, k = map(int, sys.argv[2:5])
rng = np.random.default_rng(1)
inits, nodes = [], []


def scalar(name, dtype, value):
    inits.append(helper.make_tensor(name, dtype, [], [value]))
    return name


value, scale, zero = "x", float(sys.argv[5]), int(sys.argv[6])
width = k
for i, spec in enumerate(sys.argv[7:]):
    n, ws, wz, ys, yz, relu = spec.split(",")
    n, ws, wz, ys, yz = int(n), float(ws), int(wz), float(ys), int(yz)
    w = rng.integers(-128, 128, (width, n), dtype=np.int8)
    if i == 0 and width == 64:
        w[:, 0] = 125  # for the directed input below
    inits.append(helper.make_tensor(f"w{i}", TensorProto.INT8, [width, n], w.tobytes(), raw=True))
    names = [value, scalar(f"xs{i}", TensorProto.FLOAT, scale), scalar(f"xz{i}", TensorProto.INT8, zero), f"w{i}",
             scalar(f"ws{i}", TensorProto.FLOAT, ws), scalar(f"wz{i}", TensorProto.INT8, wz),
             scalar(f"ys{i}", TensorProto.FLOAT, ys), scalar(f"yz{i}", TensorProto.INT8, yz)]
    value = f"m{i}"
    nodes.append(helper.make_node("QLinearMatMul", names, [value]))
    if relu == "relu":
        nodes.append(helper.make_node("Relu", [value], [f"r{i}"]))
        value = f"r{i}"
    scale, zero, width = ys, yz, n
graph = helper.make_graph(nodes, "mlp", [helper.make_tensor_value_info("x", TensorProto.INT8, [m, k])],
                          [helper.make_tensor_value_info(value, TensorProto.INT8, [m, width])], inits)
model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 18)], ir_version=8)
onnx.checker.check_model(model, full_check=True)
onnx.save(model, f"{out}/model.onnx")

session = onnxruntime.InferenceSession(f"{out}/model.onnx", providers=["CPUExecutionProvider"])
xs_, ys_ = [], []
for trial in range(trials):
    # Every third trial is small, so that the output is not mostly saturated.
    limit = 128 if trial % 3 else 8
    x = rng.integers(-limit, limit, (m, k), dtype=np.int8)
    if trial == 0 and k == 64:
        # The first layer's output 0 sums to -318750, which at a scale of 0.0004 is just above -127.5 exactly and -127.5
        # in float32.
        x[0, :] = [-40] * 54 + [-39] * 10
    xs_.append(x.tobytes())
    ys_.append(session.run(None, {"x": x})[0].tobytes())
open(f"{out}/inputs.bin", "wb").write(b"".join(xs_))
open(f"{out}/expected.bin", "wb").write(b"".join(ys_))
