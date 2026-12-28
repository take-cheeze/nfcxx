# Networks for scripts/onnx-nvdla.rb, quantized by onnxruntime, and by onnxsim if that is installed, with what onnxruntime answers.
#   onnx_models.py OUTDIR
# writes OUTDIR/NAME/{model.onnx,inputs.bin,reference.bin} and OUTDIR/refused/*.onnx, which have to be refused.
#   onnx_models.py digits MODEL.onnx DATADIR OUTDIR
# writes the last two for a given model on the test set of MNIST, whose four gzipped files are in DATADIR, and labels.bin. The model takes float32
# pixels from 0 to 255.
#   onnx_models.py run MODEL.onnx IMAGES.npy OUTDIR
# the same for float32 inputs from a file.
import gzip
import os
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import onnx
import onnxruntime
from onnx import TensorProto, helper, numpy_helper


def answers(path, x, out):
    """The model's first quantized tensor, and its last one, in front of a Softmax."""
    model = onnx.load(path)
    nodes, constants = list(model.graph.node), {t.name: numpy_helper.to_array(t) for t in model.graph.initializer}
    first = next(n for n in nodes if n.op_type == "QuantizeLinear")
    end = next((i for i, n in enumerate(nodes) if "Softmax" in n.op_type), len(nodes))
    last = nodes[end] if end < len(nodes) and nodes[end].op_type == "QLinearSoftmax" else next(
        n for n in reversed(nodes[:end]) if n.op_type == "DequantizeLinear" and n.input[0] not in constants)
    names = [first.output[0], last.input[0]]
    for name in names:
        if name not in [o.name for o in model.graph.output]:
            model.graph.output.append(helper.ValueInfoProto(name=name))
    options = onnxruntime.SessionOptions()
    options.graph_optimization_level = onnxruntime.GraphOptimizationLevel.ORT_DISABLE_ALL
    options.log_severity_level = 3
    options.intra_op_num_threads = 1 # an image for each thread is much quicker
    session = onnxruntime.InferenceSession(model.SerializeToString(), options, providers=["CPUExecutionProvider"])
    name = session.get_inputs()[0].name
    with ThreadPoolExecutor(min(16, os.cpu_count())) as pool:
        both = list(pool.map(lambda part: session.run(names, {name: part[None]}), x))
    for file, values in (("inputs", np.stack([a[0].transpose(1, 2, 0) for a, _ in both])), ("reference", np.stack([b[0] for _, b in both]))):
        if values.dtype == np.uint8:
            values = (values.astype(np.int16) - 128).astype(np.int8)
        with open(f"{out}/{file}.bin", "wb") as f:
            f.write(np.ascontiguousarray(values).tobytes())


if sys.argv[1] == "digits":
    model, data, out = sys.argv[2:]
    with gzip.open(f"{data}/t10k-images-idx3-ubyte.gz") as f:
        x = np.frombuffer(f.read(), np.uint8, offset=16).reshape(-1, 1, 28, 28).astype(np.float32)
    with gzip.open(f"{data}/t10k-labels-idx1-ubyte.gz") as f, open(f"{out}/labels.bin", "wb") as to:
        to.write(f.read()[8:])
    answers(model, x, out)
    sys.exit()

if sys.argv[1] == "run":
    answers(sys.argv[2], np.load(sys.argv[3], mmap_mode="r"), sys.argv[4])
    sys.exit()

from onnxruntime.quantization import CalibrationDataReader, QuantFormat, QuantType, quantize_static

try:
    from quantize import quantize
except ImportError:
    quantize = None

out = sys.argv[1]
rng = np.random.default_rng(1)


def network(shape, layers):
    """layers: (operator, attributes, shapes of the constants, which layers' outputs it takes: the last one's if not given, -1 for the input)"""
    nodes, inits, value = [], [], "x"
    for i, (op, attributes, constants, *inputs) in enumerate(layers):
        names = ["x" if j < 0 else f"v{j}" for j in inputs[0]] if inputs else [value]
        for j, c in enumerate(constants):
            if isinstance(c, tuple):
                n = np.prod(c[1:]) if op != "MatMul" else c[0]
                c = (rng.standard_normal(c) * np.sqrt(2 / n)).astype(np.float32) if j == 0 and op != "Add" else rng.uniform(-0.2, 0.2, c).astype(np.float32)
            names.append(f"c{i}_{j}")
            inits.append(numpy_helper.from_array(np.asarray(c), names[-1]))
        nodes.append(helper.make_node(op, names, [f"v{i}"], name=f"{op}{i}", **attributes))
        value = f"v{i}"
    graph = helper.make_graph(nodes, "net", [helper.make_tensor_value_info("x", TensorProto.FLOAT, [1, *shape])],
                              [helper.make_tensor_value_info(value, TensorProto.FLOAT, None)], inits)
    return onnx.shape_inference.infer_shapes(helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=8)) # the output's


def conv(k, c, size, stride=1, pad=0, group=1):
    return "Conv", dict(kernel_shape=[size, size], strides=[stride] * 2, pads=[pad] * 4, group=group), [(k, c // group, size, size), (k,)]


def pool(op, size, stride, **more):
    return op, dict(kernel_shape=[size, size], strides=[stride] * 2, **more), []


relu, relu6 = ("Relu", {}, []), ("Clip", {}, [np.float32(0), np.float32(6)])
networks = {
    "lenet": ((1, 28, 28), [conv(8, 1, 5, pad=2), relu, pool("MaxPool", 2, 2), conv(16, 8, 5), relu, pool("MaxPool", 2, 2), ("Flatten", {}, []),
                            ("Gemm", dict(transB=1), [(32, 400), (32,)]), relu, ("Gemm", dict(transB=1), [(10, 32), (10,)]), ("Softmax", {}, [])]),
    "mobile": ((3, 32, 32), [conv(16, 3, 3, 2, 1), relu6, conv(16, 16, 3, 1, 1, 16), relu6, conv(32, 16, 1), relu6, conv(32, 32, 3, 2, 1, 32), relu6,
                             conv(24, 32, 1), relu6, ("GlobalAveragePool", {}, []), ("Flatten", {}, []), ("Gemm", dict(transB=1), [(10, 24), (10,)])]),
    "pools": ((2, 25, 19), [conv(12, 2, 3, 1, 1), relu, pool("MaxPool", 3, 2, ceil_mode=1), conv(20, 12, 3, 1, 0), pool("AveragePool", 3, 2),
                            ("Reshape", {}, [np.array([1, -1])]), ("MatMul", {}, [(20 * 4 * 3, 7)]), ("Add", {}, [(7,)])]),
    # Two blocks as ResNet has them, the second with a shortcut that is a layer too, and one that adds before the activation.
    "residual": ((3, 32, 32), [conv(16, 3, 3, 1, 1), relu, conv(16, 16, 3, 1, 1), relu, conv(16, 16, 3, 1, 1), ("Add", {}, [], [4, 1]), relu,
                               conv(32, 16, 3, 2, 1), relu, conv(32, 32, 3, 1, 1), (*conv(32, 16, 1, 2), [6]), ("Add", {}, [], [9, 10]), relu,
                               conv(32, 32, 3, 1, 1), ("Add", {}, [], [12, 13]), relu, ("GlobalAveragePool", {}, []), ("Flatten", {}, []),
                               ("Gemm", dict(transB=1), [(10, 32), (10,)])]),
    # The network's input used twice, a tensor added to itself, a constant and a Relu behind something that is used elsewhere too.
    "shared": ((8, 14, 14), [conv(8, 8, 3, 1, 1), ("Add", {}, [], [0, -1]), ("Add", {}, [], [1, 1]), relu, ("Add", {}, [], [3, 1]),
                             pool("MaxPool", 2, 2), ("Flatten", {}, []), ("Gemm", dict(transB=1), [(6, 392), (6,)])]),
    "windows": ((3, 30, 26), [conv(8, 3, 3), relu, pool("MaxPool", 9, 1, pads=[4] * 4), conv(12, 8, 1), ("GlobalAveragePool", {}, []),
                              ("Flatten", {}, []), ("Gemm", dict(transB=1), [(10, 12), (10,)])]),
    # The average of 4 is often half of a step, which onnxruntime rounds to even and the module away from 0.
    "halves": ((8, 12, 12), [conv(16, 8, 3), pool("AveragePool", 2, 2), ("Flatten", {}, []), ("Gemm", dict(transB=1), [(6, 400), (6,)])]),
}


# What the module cannot run, which the CPU does, with layers of the module before and behind: each in the formats that have it.
dilated = lambda k, c: ("Conv", dict(kernel_shape=[3, 3], dilations=[2, 2], pads=[2] * 4), [(k, c, 3, 3), (k,)])
grouped = ("Conv", dict(kernel_shape=[3, 3], group=4, strides=[2, 2], pads=[1] * 4), [(12, 3, 3, 3), (12,)])
on_cpu = {
    # the first on the image, the second between two of the module
    "dilations": ((2, 13, 11), [dilated(12, 2), ("Relu", {}, []), conv(12, 12, 3, 1, 1), dilated(9, 12), conv(10, 9, 3)]),
    "groups": ((2, 13, 11), [conv(12, 2, 3, 1, 1), ("Relu", {}, []), grouped, ("Relu", {}, []), conv(10, 12, 3)]),
    "broadcast": ((2, 9, 9), [conv(12, 2, 3), ("Relu", {}, []), ("GlobalAveragePool", {}, []), ("Add", {}, [], [1, 2]), ("Relu", {}, []), conv(10, 12, 3)]),
    "padded": ((2, 9, 9), [conv(12, 2, 3, 1, 1), ("Relu", {}, []), ("AveragePool", dict(kernel_shape=[3, 3], strides=[2, 2], pads=[1] * 4), []),
                                    conv(10, 12, 3)]),
    "sigmoid": ((2, 9, 9), [conv(12, 2, 3), ("Sigmoid", {}, []), conv(12, 12, 3), ("Tanh", {}, []), conv(10, 12, 3)]),
}


class Data(CalibrationDataReader):
    def __init__(self, x):
        self.parts = iter([{"x": part[None]} for part in x])

    def get_next(self):
        return next(self.parts, None)


def images(shape, n):  # smooth, so that they are not all the same to a network
    x = rng.standard_normal((n, *shape)).astype(np.float32)
    for axis in (2, 3):
        x = (x + np.roll(x, 1, axis) + np.roll(x, 2, axis)) / 2
    return np.clip(x * rng.uniform(0.3, 1.5, (n, 1, 1, 1)), -3, 3).astype(np.float32)


for name, (shape, layers) in networks.items():
    rng = np.random.default_rng(list(name.encode())) # a network's numbers do not depend on the other ones
    os.makedirs(f"{out}/{name}")
    onnx.save(network(shape, layers), f"{out}/{name}/float.onnx")
    x = images(shape, 60)
    for kind, form, activation, each in (("qdq-u8", QuantFormat.QDQ, QuantType.QUInt8, False), ("qdq-s8-each", QuantFormat.QDQ, QuantType.QInt8, True),
                                         ("qop-u8-each", QuantFormat.QOperator, QuantType.QUInt8, True), ("qop-s8", QuantFormat.QOperator, QuantType.QInt8, False)):
        d = f"{out}/{name}-{kind}"
        os.makedirs(d)
        quantize_static(f"{out}/{name}/float.onnx", f"{d}/model.onnx", Data(x[:40]), quant_format=form, activation_type=activation,
                        weight_type=QuantType.QInt8, per_channel=each)
        answers(f"{d}/model.onnx", x[40:], d)
    if quantize:
        os.makedirs(f"{out}/{name}-onnxsim")
        onnx.save(quantize(onnx.load(f"{out}/{name}/float.onnx"), x[:40]), f"{out}/{name}-onnxsim/model.onnx")
        answers(f"{out}/{name}-onnxsim/model.onnx", x[40:], f"{out}/{name}-onnxsim")

for name, (shape, layers) in on_cpu.items():
    rng = np.random.default_rng(list(name.encode()))
    os.makedirs(f"{out}/{name}")
    onnx.save(network(shape, layers), f"{out}/{name}/float.onnx")
    x = images(shape, 60)
    kinds = [("qdq-u8", QuantFormat.QDQ, QuantType.QUInt8, False), ("qdq-s8-each", QuantFormat.QDQ, QuantType.QInt8, True)]
    if name != "sigmoid":
        kinds.append(("qop-u8-each", QuantFormat.QOperator, QuantType.QUInt8, True))
    for kind, form, activation, each in kinds:
        d = f"{out}/{name}-{kind}"
        os.makedirs(d)
        quantize_static(f"{out}/{name}/float.onnx", f"{d}/model.onnx", Data(x[:40]), quant_format=form, activation_type=activation,
                        weight_type=QuantType.QInt8, per_channel=each)
        answers(f"{d}/model.onnx", x[40:], d)

# What cannot be done has to be said.
os.makedirs(f"{out}/refused")
x = images((2, 9, 9), 8)
sigmoid = ("Sigmoid", {}, [])
onnx.save(network((2, 9, 9), [conv(8, 2, 3), sigmoid]), f"{out}/refused/sigmoid.float")
# QLinearSigmoid, which the converter does not take
quantize_static(f"{out}/refused/sigmoid.float", f"{out}/refused/qlinear-sigmoid.onnx", Data(x), quant_format=QuantFormat.QOperator)
onnx.save(network((2, 9, 9), [conv(8, 2, 3), relu]), f"{out}/refused/float.onnx")
