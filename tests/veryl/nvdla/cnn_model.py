# Trains a small convolutional classifier of handwritten digits, makes it int8 and writes it for tests/veryl/litex/cnn.cpp.
#   cnn_model.py DATADIR OUTDIR
# DATADIR has the four files of MNIST, gzipped. Written are model.onnx (QLinearConv), cnn.npz (what pack writes the files of
# the module from, below), inputs.bin (the 10000 test images), expected.bin (the 10 outputs for each) and labels.bin.
#   cnn_model.py pack KERNELS MODELDIR OUTDIR
# writes weights.bin, operands.bin and cnn.h from MODELDIR/cnn.npz for a module that computes KERNELS kernels at a time.
import gzip
import sys

import numpy as np

#          kernels, kernel, stride, padding before and after
LAYERS = [(16, 3, 2, (1, 1)), (32, 3, 2, (1, 1)), (32, 3, 2, (1, 1)), (10, 4, 1, (0, 0))]  # 28 -> 14 -> 7 -> 4 -> 1


def pack(kernels, model, out):
    model = np.load(f"{model}/cnn.npz")
    weights, operands, text = b"", b"", ""
    size, channels = 28, 1
    for i, (k, kernel, stride, pad) in enumerate(LAYERS):
        w = model[f"w{i}"]  # [rows][columns][channels][kernels]
        rounded = (k + kernels - 1) // kernels * kernels
        if i == 0:  # driver.h's image: a kernel's row is an atom, with its last weight at the end
            assert channels == 1 and kernel <= 8
            columns, atoms = 1, 1
            whole = np.zeros((kernel, 1, 8, rounded), np.int8)
            whole[:, 0, 8 - kernel:, :k] = w[:, :, 0]
        else:
            columns, atoms = kernel, (channels + 7) // 8
            whole = np.zeros((kernel, kernel, atoms * 8, rounded), np.int8)
            whole[:, :, :channels, :k] = w
        text += (f"    {{{{{size}, {size}, {channels}, {k}, {kernel}, {kernel}, {stride}, {stride}, {pad[0]}, {pad[1]}, {pad[0]}, {pad[1]}, "
                 f"{model[f'zero{i}']}, 0, {model[f'bias_shift{i}']}, {model[f'shift{i}']}, {'true' if i < len(LAYERS) - 1 else 'false'}, {'false' if i else 'true'}}}, "
                 f"{len(weights)}, {len(operands)}}},\n")
        for group in range(0, rounded, 8):
            part = whole[:, :, :, group:group + 8].reshape(kernel, columns, atoms, 8, -1)
            weights += part.transpose(2, 0, 1, 4, 3).tobytes()
        operand = np.zeros((rounded, 2), np.int16)
        operand[:k, 0], operand[:k, 1] = model[f"bias{i}"], model[f"multiplier{i}"]
        operands += operand.tobytes()
        size, channels = (size + sum(pad) - kernel) // stride + 1, k
    for name, data in (("weights", weights), ("operands", operands)):
        with open(f"{out}/{name}.bin", "wb") as f:
            f.write(data)
    with open(f"{out}/cnn.h", "w") as f:
        f.write("// by cnn_model.py: each layer, and where its weights and operands begin in the files, in bytes\n"
                f"static const struct {{ Layer l; int weight, operand; }} net[] = {{\n{text}}};\n"
                f"#define WEIGHT_BYTES {len(weights)}\n#define OPERAND_BYTES {len(operands)}\n")


if sys.argv[1] == "pack":
    pack(int(sys.argv[2]), *sys.argv[3:])
    sys.exit()

import onnx
import onnxruntime
from onnx import TensorProto, helper

data, out = sys.argv[1:]


def idx(name, header):
    with gzip.open(f"{data}/{name}.gz") as f:
        return np.frombuffer(f.read(), np.uint8, offset=header)


images, labels = idx("train-images-idx3-ubyte", 16).reshape(-1, 28, 28, 1), idx("train-labels-idx1-ubyte", 8)
tests, answers = idx("t10k-images-idx3-ubyte", 16).reshape(-1, 28, 28, 1), idx("t10k-labels-idx1-ubyte", 8)


def windows(x, layer, value=0):
    """[image][row][column][the kernel's rows * columns * channels]"""
    _, kernel, stride, pad = layer
    x = np.pad(x, ((0, 0), pad, pad, (0, 0)), constant_values=value)
    view = np.lib.stride_tricks.sliding_window_view(x, (kernel, kernel), (1, 2))[:, ::stride, ::stride]
    return x.shape, view.transpose(0, 1, 2, 4, 5, 3).reshape(*view.shape[:3], -1)


# Adam on the cross entropy, in float32.
rng = np.random.default_rng(1)
params, channels = [], 1
for k, kernel, _, _ in LAYERS:
    n = kernel * kernel * channels
    params += [(rng.standard_normal((n, k)) * np.sqrt(2 / n)).astype(np.float32), np.zeros(k, np.float32)]
    channels = k
m, v = [np.zeros_like(p) for p in params], [np.zeros_like(p) for p in params]


def forward(x):
    kept = []
    for i, layer in enumerate(LAYERS):
        shape, win = windows(x, layer)
        x = win @ params[2 * i] + params[2 * i + 1]
        if i < len(LAYERS) - 1:
            x = np.maximum(x, 0)
        kept.append((shape, win, x))
    return kept


EPOCHS, step = 6, 0
batches = 468
for epoch in range(EPOCHS):
    for batch in np.array_split(rng.permutation(len(images)), batches):
        kept = forward(images[batch].astype(np.float32) / 255)
        z = kept[-1][2].reshape(len(batch), 10)
        p = np.exp(z - z.max(1, keepdims=True))
        p /= p.sum(1, keepdims=True)
        p[np.arange(len(batch)), labels[batch]] -= 1
        g = (p / len(batch)).reshape(-1, 1, 1, 10)
        grads = []
        for i in reversed(range(len(LAYERS))):
            shape, win, y = kept[i]
            _, kernel, stride, pad = LAYERS[i]
            if i < len(LAYERS) - 1:
                g = g * (y > 0)
            flat = g.reshape(-1, g.shape[-1])
            grads = [win.reshape(-1, win.shape[-1]).T @ flat, flat.sum(0)] + grads
            if i:
                back = (flat @ params[2 * i].T).reshape(*g.shape[:3], kernel, kernel, -1)
                g = np.zeros(shape, np.float32)
                for r in range(kernel):
                    for s in range(kernel):
                        g[:, r:r + stride * back.shape[1]:stride, s:s + stride * back.shape[2]:stride] += back[:, :, :, r, s]
                g = g[:, pad[0]:shape[1] - pad[1], pad[0]:shape[2] - pad[1]]
        step += 1
        rate = 0.003 * (1 - step / (EPOCHS * batches + 1))
        for i, g in enumerate(grads):
            m[i] = 0.9 * m[i] + 0.1 * g
            v[i] = 0.999 * v[i] + 0.001 * g * g
            params[i] -= rate * (m[i] / (1 - 0.9**step)) / (np.sqrt(v[i] / (1 - 0.999**step)) + 1e-8)

# int8: a pixel p is p - 128 at a scale of 1/255, the rest is symmetric; a scale for each kernel's weights. The module computes
# round((sum + bias * 2**bias_shift) * multiplier / 2**shift) of 16-bit biases and multipliers, so the weights' scales are taken to
# be what makes that exact, and the ONNX model has the same numbers.
xs = (tests.astype(np.int16) - 128).astype(np.int8)
floating = forward(tests.astype(np.float32) / 255)
sample = forward(images[:5000].astype(np.float32) / 255)
model, inits, nodes = {}, [], []
scale, zero, value, channels = 1 / 255, -128, "x", 1
reference = xs
for i, layer in enumerate(LAYERS):
    k, kernel, stride, pad = layer
    out_scale = float(np.abs(sample[i][2]).max()) / 127
    w_scale = np.abs(params[2 * i]).max(0) / 127
    q = np.round(params[2 * i] / w_scale).astype(np.int8)
    ratio = scale * w_scale / out_scale
    shift = min(31, int(np.floor(np.log2(32767 / ratio.max()))))
    multiplier = np.round(ratio * 2.0**shift).astype(np.int64)
    w_scale = multiplier / 2.0**shift * out_scale / scale
    bias = params[2 * i + 1] / (scale * w_scale) - zero * q.astype(np.int64).sum(0)
    bias_shift = max(0, int(np.ceil(np.log2(np.abs(bias).max() / 32767))))
    bias = np.round(bias / 2**bias_shift).astype(np.int64)
    model |= {f"w{i}": q.reshape(kernel, kernel, channels, k), f"bias{i}": bias, f"multiplier{i}": multiplier,
              f"bias_shift{i}": bias_shift, f"shift{i}": shift, f"zero{i}": zero}

    # What the module has to answer.
    win = windows(reference, layer, zero)[1]
    total = np.stack([(part.astype(np.float32) @ q.astype(np.float32)).astype(np.int64) for part in win])  # exact below 2**24
    total = (total + bias * 2**bias_shift) * multiplier
    rounded = np.sign(total) * ((np.abs(total) + 2**(shift - 1)) >> shift)
    reference = np.clip(rounded, 0 if i < len(LAYERS) - 1 else -128, 127).astype(np.int8)

    full = (bias * 2**bias_shift + zero * q.astype(np.int64).sum(0)).astype(np.int32)
    arrays = {"xs": np.float32(scale), "xz": np.int8(zero), "w": q.reshape(kernel, kernel, channels, k).transpose(3, 2, 0, 1),
              "ws": w_scale.astype(np.float32), "wz": np.zeros(k, np.int8), "ys": np.float32(out_scale), "yz": np.int8(0), "b": full}
    inits += [onnx.numpy_helper.from_array(np.asarray(a), f"{n}{i}") for n, a in arrays.items()]
    nodes.append(helper.make_node("QLinearConv", [value] + [f"{n}{i}" for n in arrays], [f"c{i}"], strides=[stride] * 2,
                                  pads=[pad[0], pad[0], pad[1], pad[1]]))
    value = f"c{i}"
    if i < len(LAYERS) - 1:
        nodes.append(helper.make_node("Relu", [value], [f"r{i}"]))
        value = f"r{i}"
    scale, zero, channels = out_scale, 0, k
np.savez(f"{out}/cnn.npz", **model)
graph = helper.make_graph(nodes, "cnn", [helper.make_tensor_value_info("x", TensorProto.INT8, [None, 1, 28, 28])],
                          [helper.make_tensor_value_info(value, TensorProto.INT8, [None, 10, 1, 1])], inits)
onnx_model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 18)], ir_version=8)
onnx.checker.check_model(onnx_model, full_check=True)
onnx.save(onnx_model, f"{out}/model.onnx")
session = onnxruntime.InferenceSession(f"{out}/model.onnx", providers=["CPUExecutionProvider"])
ys = np.concatenate([session.run(None, {"x": part.transpose(0, 3, 1, 2)})[0] for part in np.array_split(xs, 100)]).reshape(-1, 10)
reference = reference.reshape(-1, 10)
apart = np.abs(ys.astype(int) - reference).max(1)

for name, array in (("inputs", xs), ("expected", reference), ("labels", answers)):
    with open(f"{out}/{name}.bin", "wb") as f:
        f.write(array.tobytes())
print(f"right of 10000: {(floating[-1][2].reshape(-1, 10).argmax(1) == answers).sum()} in float32, {(reference.argmax(1) == answers).sum()} in "
      f"int8; onnxruntime: {(ys.argmax(1) == answers).sum()}, {(apart > 0).sum()} answers not the same, by {apart.max()} at most")
