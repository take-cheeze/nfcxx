# MLPerf Tiny's image classification network, ResNet-8 on CIFAR-10, for scripts/onnx-nvdla.rb and tests/veryl/litex/run.sh.
#   resnet8.py pretrainedResnet.h5 cifar-10-binary.tar.gz OUTDIR
# The first is from https://github.com/mlcommons/tiny (benchmark/training/image_classification/trained_models), the second from
# https://www.cs.toronto.edu/~kriz/cifar.html. Writes model.onnx, which onnxruntime quantized to int8 with images of the training set, and of the
# 10000 test images inputs.bin, labels.bin and reference.bin, onnxruntime's outputs in front of the Softmax. Needs h5py, onnx and onnxruntime.
import json
import os
import subprocess
import sys
import tarfile

import h5py
import numpy as np
import onnx
import onnxruntime
from onnx import TensorProto, helper, numpy_helper
from onnxruntime.quantization import CalibrationDataReader, QuantFormat, QuantType, quantize_static

weights, data, out = sys.argv[1:]
os.makedirs(out, exist_ok=True)


def images(name):
    with tarfile.open(data) as tar:
        file = next(m for m in tar if m.name.endswith("/" + name))
        rows = np.frombuffer(tar.extractfile(file).read(), np.uint8).reshape(-1, 3073)
    return rows[:, 1:].reshape(-1, 3, 32, 32).astype(np.float32), rows[:, 0]


# Keras' layers one by one; a batch normalization becomes a part of the convolution in front of it.
h5 = h5py.File(weights)
layers = [(l["class_name"], l["name"], l["config"], [n[0] for n in l["inbound_nodes"][0]] if l["inbound_nodes"] else [])
          for l in json.loads(h5.attrs["model_config"])["config"]["layers"]]


def weight(layer, name):
    return np.array(h5["model_weights"][layer][layer][name + ":0"])


nodes, inits, value, size, params = [], [], {}, {}, {}
for kind, name, config, inputs in layers:
    ins = [value[i] for i in inputs]
    value[name], size[name] = name, size[inputs[0]] if inputs else 32
    if kind == "InputLayer":
        value[name] = "x"
    elif kind == "Conv2D":
        (kernel, _), (stride, _) = config["kernel_size"], config["strides"]
        assert config["padding"] == "same" and config["activation"] == "linear"
        size[name] = -(-size[name] // stride)
        pad = max((size[name] - 1) * stride + kernel - size[inputs[0]], 0)
        params[name] = [weight(name, "kernel").transpose(3, 2, 0, 1), weight(name, "bias")]
        nodes.append(helper.make_node("Conv", [*ins, name + "_w", name + "_b"], [name], name=name, kernel_shape=[kernel] * 2, strides=[stride] * 2,
                                      pads=[pad // 2] * 2 + [pad - pad // 2] * 2))
    elif kind == "BatchNormalization":
        value[name] = ins[0]
        w, b = params[ins[0]]
        scale = weight(name, "gamma") / np.sqrt(weight(name, "moving_variance") + config["epsilon"])
        params[ins[0]] = [w * scale[:, None, None, None], (b - weight(name, "moving_mean")) * scale + weight(name, "beta")]
    elif kind == "Activation":
        assert config["activation"] == "relu"
        nodes.append(helper.make_node("Relu", ins, [name], name=name))
    elif kind == "Add":
        nodes.append(helper.make_node("Add", ins, [name], name=name))
    elif kind == "AveragePooling2D":
        nodes.append(helper.make_node("AveragePool", ins, [name], name=name, kernel_shape=config["pool_size"], strides=config["strides"]))
    elif kind == "Flatten":
        nodes.append(helper.make_node("Flatten", ins, [name], name=name))
    elif kind == "Dense":
        params[name] = [weight(name, "kernel").T, weight(name, "bias")]
        nodes += [helper.make_node("Gemm", [*ins, name + "_w", name + "_b"], [name], name=name, transB=1),
                  helper.make_node("Softmax", [name], ["y"], name="softmax")]
    else:
        raise ValueError(kind)
for name, (w, b) in params.items():
    inits += [numpy_helper.from_array(w.astype(np.float32), name + "_w"), numpy_helper.from_array(b.astype(np.float32), name + "_b")]
graph = helper.make_graph(nodes, "resnet8", [helper.make_tensor_value_info("x", TensorProto.FLOAT, [None, 3, 32, 32])],
                          [helper.make_tensor_value_info("y", TensorProto.FLOAT, [None, 10])], inits)
onnx.save(helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=8), f"{out}/float.onnx")


class Data(CalibrationDataReader):
    def __init__(self, x):
        self.parts = iter(np.split(x, len(x) // 50))

    def get_next(self):
        part = next(self.parts, None)
        return None if part is None else {"x": part}


quantize_static(f"{out}/float.onnx", f"{out}/model.onnx", Data(images("data_batch_1.bin")[0][:500]), quant_format=QuantFormat.QDQ,
                activation_type=QuantType.QInt8, weight_type=QuantType.QInt8, per_channel=True)
x, labels = images("test_batch.bin")
for name in "float", "model":
    session = onnxruntime.InferenceSession(f"{out}/{name}.onnx", providers=["CPUExecutionProvider"])
    right = sum((session.run(None, {"x": part})[0].argmax(1) == l).sum() for part, l in zip(np.split(x, 100), np.split(labels, 100)))
    print(f"{name}.onnx: {right} of {len(x)} right in onnxruntime")
labels.tofile(f"{out}/labels.bin")
np.save(f"{out}/images.npy", x)
subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "onnx_models.py"), "run", f"{out}/model.onnx",
                f"{out}/images.npy", out], check=True)
os.remove(f"{out}/images.npy")
