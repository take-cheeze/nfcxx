# Writes a QLinearMatMul model and, computed by onnxruntime, the outputs it must give on random inputs.
#   make_model.py OUTDIR M K N XS XZ WS WZ YS YZ relu|none
import sys
import numpy as np
import onnx
import onnxruntime
from onnx import TensorProto, helper

out = sys.argv[1]
m, k, n = map(int, sys.argv[2:5])
xs, ws, ys = float(sys.argv[5]), float(sys.argv[7]), float(sys.argv[9])
xz, wz, yz = int(sys.argv[6]), int(sys.argv[8]), int(sys.argv[10])
relu = sys.argv[11] == "relu"
rng = np.random.default_rng(1)
w = rng.integers(-128, 128, (k, n), dtype=np.int8)
if k == 64:
    w[:, 0] = 125  # for the directed input below


def scalar(name, dtype, value):
    return helper.make_tensor(name, dtype, [], [value])


inits = [helper.make_tensor("w", TensorProto.INT8, [k, n], w.tobytes(), raw=True)]
for name, value in (("xs", xs), ("ws", ws), ("ys", ys)):
    inits.append(scalar(name, TensorProto.FLOAT, value))
for name, value in (("xz", xz), ("wz", wz), ("yz", yz)):
    inits.append(scalar(name, TensorProto.INT8, value))
mm = "h" if relu else "y"
nodes = [helper.make_node("QLinearMatMul", ["x", "xs", "xz", "w", "ws", "wz", "ys", "yz"], [mm])]
if relu:
    nodes.append(helper.make_node("Relu", ["h"], ["y"]))
graph = helper.make_graph(nodes, "layer", [helper.make_tensor_value_info("x", TensorProto.INT8, [m, k])],
                          [helper.make_tensor_value_info("y", TensorProto.INT8, [m, n])], inits)
model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 18)], ir_version=8)
onnx.checker.check_model(model, full_check=True)
onnx.save(model, f"{out}/model.onnx")

session = onnxruntime.InferenceSession(f"{out}/model.onnx", providers=["CPUExecutionProvider"])
xs_, ys_ = [], []
for trial in range(100):
    # Every third trial is small, so that the output is not mostly saturated.
    limit = 128 if trial % 3 else 8
    x = rng.integers(-limit, limit, (m, k), dtype=np.int8)
    if trial == 0 and k == 64:
        # Output 0 sums to -318750, which at a scale of 0.0004 is just above -127.5 exactly and -127.5 in float32.
        x[0, :] = [-40] * 54 + [-39] * 10
    xs_.append(x.tobytes())
    ys_.append(session.run(None, {"x": x})[0].tobytes())
open(f"{out}/inputs.bin", "wb").write(b"".join(xs_))
open(f"{out}/expected.bin", "wb").write(b"".join(ys_))
