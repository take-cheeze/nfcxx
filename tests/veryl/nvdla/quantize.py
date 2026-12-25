# onnxsim's static quantizer as scripts/onnx-nvdla.rb needs it: every tensor of the network in int8 or uint8, a scale for each kernel.
#
# int4() then puts weights of 4 bits into its 1x1 convolutions and fully connected layers. onnxsim's quantizer has 8 bits for weights, and what it
# has to choose how each is rounded (AdaRound, GPTQ and others) is not for convolutions.
import numpy as np
import onnx
import onnx.version_converter
import onnxruntime
import onnxsim
from onnx import numpy_helper


def simplified(model, shape):
    name = model.graph.input[0].name
    model, same = onnxsim.simplify(model, overwrite_input_shapes={name: [1, *shape]})
    assert same
    if next(o.version for o in model.opset_import if o.domain in ("", "ai.onnx")) < 13:
        model = onnx.version_converter.convert_version(model, 17)
    return model


def quantize(model, images, method="mse"):
    """model: float32, with one input; images: [image][channel][row][column] to calibrate with, of which it takes one at a time"""
    model = simplified(model, images.shape[1:])
    name = model.graph.input[0].name
    return onnxsim.quantize_static(model, [{name: image[None]} for image in images], method=method, full_graph=True)


def moments(model, names, images):
    """of each of the tensors: the mean of x * x^T and that of x, over the positions and the images, x being the channels at one position"""
    model = onnx.ModelProto.FromString(model.SerializeToString())
    model.graph.output.extend(onnx.ValueInfoProto(name=name) for name in names)
    session = onnxruntime.InferenceSession(model.SerializeToString(), providers=["CPUExecutionProvider"])
    sums = None
    for image in images:
        values = [v[0].reshape(v.shape[1], -1) for v in session.run(names, {session.get_inputs()[0].name: image[None]})]
        of_image = [(v @ v.T / v.shape[1], v.mean(1)) for v in values]
        sums = [(a + c, b + d) for (a, b), (c, d) in zip(sums, of_image)] if sums else [(a.astype(np.float64), b.astype(np.float64)) for a, b in of_image]
    return {name: (a / len(images), b / len(images)) for name, (a, b) in zip(names, sums)}


def scales(weights, bits, covariance):
    """a scale for each kernel. With 4 bits the one for which rounding to nearest changes the output least; the largest weights may be cut."""
    top = 2 ** (bits - 1) - 1
    largest = np.maximum(np.abs(weights).max(1), 1e-9)
    best, least = largest / top, np.full(len(weights), np.inf)
    for share in np.linspace(0.3, 1, 36) if bits == 4 else []:
        scale = largest * share / top
        off = np.clip(np.round(weights / scale[:, None]), -top - 1, top) * scale[:, None] - weights
        error = ((off @ covariance) * off).sum(1)
        best, least = np.where(error < least, scale, best), np.minimum(error, least)
    return best


def gptq(weights, scale, covariance, bits, damp=0.01):
    """GPTQ (Frantar et al.): rounds the weights of one input channel after the other, those of the largest first, and each time changes the ones
    that are left to make up for the error, as far as the inputs go together"""
    n = len(covariance)
    h = covariance + np.eye(n) * (damp * np.trace(covariance) / n + 1e-12)
    order = np.argsort(-np.diag(h))
    factor = np.linalg.cholesky(np.linalg.inv(h[order][:, order])).T
    left, rounded = weights[:, order].copy(), np.zeros_like(weights)
    for begin in range(0, n, 64):
        end = min(begin + 64, n)
        errors = np.zeros((len(left), end - begin))
        for i in range(begin, end):
            q = np.clip(np.round(left[:, i] / scale), -(2 ** (bits - 1)), 2 ** (bits - 1) - 1)
            rounded[:, order[i]] = q
            errors[:, i - begin] = (left[:, i] - q * scale) / factor[i, i]
            left[:, i + 1:end] -= np.outer(errors[:, i - begin], factor[i, i + 1:end])
        left[:, end:] -= errors @ factor[begin:end, end:]
    return rounded


def int4(model, quantized, images, least=0):
    """changes `quantized`, what quantize() made of model: the 1x1 convolutions and Gemms with `least` weights or more get weights from -8 to 7
    (still stored as int8), the others with the same method 8 bits. The biases make up for the mean of what each layer's rounding changes."""
    model = simplified(model, images.shape[1:])
    floats = {i.name: i for i in model.graph.initializer}
    stored = {i.name: i for i in quantized.graph.initializer}
    made_by = {output: node for node in quantized.graph.node for output in node.output}
    nodes = {n.name: n for n in model.graph.node if n.op_type == "Gemm" or n.op_type == "Conv" and list(floats[n.input[1]].dims[2:]) == [1, 1]}
    of_inputs = moments(model, list(dict.fromkeys(n.input[0] for n in nodes.values())), images)
    for node in quantized.graph.node:
        if node.name not in nodes:
            continue
        name = nodes[node.name].input
        exact = numpy_helper.to_array(floats[name[1]])
        weights, bias = exact.reshape(len(exact), -1).astype(np.float64), numpy_helper.to_array(floats[name[2]])
        bits = 4 if exact.size >= least else 8
        second, mean = of_inputs[name[0]]
        covariance = second - np.outer(mean, mean) # the bias makes up for the mean
        scale = scales(weights, bits, covariance)
        rounded = gptq(weights, scale, covariance, bits)
        bias = bias + (weights - rounded * scale[:, None]) @ mean
        from_input, from_weight, from_bias = (made_by[i].input for i in node.input)
        scale = scale.astype(np.float32)
        bias_scale = scale * numpy_helper.to_array(stored[from_input[1]])
        for tensor, value in ((from_weight[0], rounded.reshape(exact.shape).astype(np.int8)), (from_weight[1], scale), (from_bias[1], bias_scale),
                              (from_bias[0], np.round(bias / bias_scale).astype(np.int32))):
            stored[tensor].CopyFrom(numpy_helper.from_array(value, tensor))
    return quantized
