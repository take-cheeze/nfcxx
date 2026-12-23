# Trains a 784-32-10 classifier of handwritten digits and writes it as scripts/onnx-veryl.rb takes it (no biases), with
# the 10000 test images, what onnxruntime answers for them and their labels.
#   mnist_model.py DATADIR OUTDIR
# DATADIR has the four files of MNIST (http://yann.lecun.com/exdb/mnist/), gzipped.
import gzip
import sys

import numpy as np
import onnx
import onnxruntime
from onnx import TensorProto, helper

data, out = sys.argv[1:]


def idx(name, header):
    with gzip.open(f"{data}/{name}.gz") as f:
        return np.frombuffer(f.read(), np.uint8, offset=header)


images, labels = idx("train-images-idx3-ubyte", 16).reshape(-1, 784), idx("train-labels-idx1-ubyte", 8)
tests, answers = idx("t10k-images-idx3-ubyte", 16).reshape(-1, 784), idx("t10k-labels-idx1-ubyte", 8)

# Adam on the cross entropy, in float32.
rng = np.random.default_rng(1)
x_all = images.astype(np.float32) / 255
w = [(rng.standard_normal(s) * np.sqrt(2 / s[0])).astype(np.float32) for s in ((784, 32), (32, 10))]
m, v = [np.zeros_like(p) for p in w], [np.zeros_like(p) for p in w]
step = 0
for epoch in range(25):
    rate = 0.002 * (1 - epoch / 25)
    for batch in np.array_split(rng.permutation(len(x_all)), 468):
        x = x_all[batch]
        h = np.maximum(x @ w[0], 0)
        z = h @ w[1]
        p = np.exp(z - z.max(1, keepdims=True))
        p /= p.sum(1, keepdims=True)
        p[np.arange(len(batch)), labels[batch]] -= 1
        p /= len(batch)
        grads = [x.T @ ((p @ w[1].T) * (h > 0)), h.T @ p]
        step += 1
        for i, g in enumerate(grads):
            m[i] = 0.9 * m[i] + 0.1 * g
            v[i] = 0.999 * v[i] + 0.001 * g * g
            w[i] -= rate * (m[i] / (1 - 0.9**step)) / (np.sqrt(v[i] / (1 - 0.999**step)) + 1e-8)

# int8: a pixel p is p - 128 at a scale of 1/255; the rest is symmetric. The hidden zero point is 0, where Relu clamps.
hidden = np.maximum(x_all @ w[0], 0)
h_scale, y_scale = float(hidden.max()) / 127, float(np.abs(hidden @ w[1]).max()) / 127
x_scale, x_zero = 1 / 255, -128
inits, nodes = [], []


def scalar(name, dtype, value):
    inits.append(helper.make_tensor(name, dtype, [], [value]))
    return name


value, scale, zero = "x", x_scale, x_zero
for i, (weights, out_scale) in enumerate(zip(w, (h_scale, y_scale))):
    w_scale = float(np.abs(weights).max()) / 127
    q = np.round(weights / w_scale).astype(np.int8)
    inits.append(helper.make_tensor(f"w{i}", TensorProto.INT8, list(q.shape), q.tobytes(), raw=True))
    names = [value, scalar(f"xs{i}", TensorProto.FLOAT, scale), scalar(f"xz{i}", TensorProto.INT8, zero), f"w{i}",
             scalar(f"ws{i}", TensorProto.FLOAT, w_scale), scalar(f"wz{i}", TensorProto.INT8, 0),
             scalar(f"ys{i}", TensorProto.FLOAT, out_scale), scalar(f"yz{i}", TensorProto.INT8, 0)]
    value = f"m{i}"
    nodes.append(helper.make_node("QLinearMatMul", names, [value]))
    if i == 0:
        nodes.append(helper.make_node("Relu", [value], ["r"]))
        value = "r"
    scale, zero = out_scale, 0
graph = helper.make_graph(nodes, "mnist", [helper.make_tensor_value_info("x", TensorProto.INT8, [1, 784])],
                          [helper.make_tensor_value_info(value, TensorProto.INT8, [1, 10])], inits)
model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 18)], ir_version=8)
onnx.checker.check_model(model, full_check=True)
onnx.save(model, f"{out}/model.onnx")

session = onnxruntime.InferenceSession(f"{out}/model.onnx", providers=["CPUExecutionProvider"])
xs = (tests.astype(np.int16) - 128).astype(np.int8)
ys = np.concatenate([session.run(None, {"x": x[None]})[0] for x in xs])
for name, array in (("inputs", xs), ("expected", ys), ("labels", answers)):
    with open(f"{out}/{name}.bin", "wb") as f:
        f.write(array.tobytes())
floating = (np.maximum(tests.astype(np.float32) / 255 @ w[0], 0) @ w[1]).argmax(1)
print(f"right of 10000: {(floating == answers).sum()} in float32, {(ys.argmax(1) == answers).sum()} in int8 (onnxruntime)")
