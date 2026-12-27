# onnxsim's static quantizer as scripts/onnx-nvdla.rb needs it: every tensor of the network in int8 or uint8, a scale for each kernel.
import numpy as np
import onnx
import onnx.version_converter
import onnxruntime
import onnxsim
from onnx import numpy_helper


def quantize(model, images, method="mse"):
    """model: float32, with one input; images: [image][channel][row][column] to calibrate with, of which it takes one at a time"""
    name = model.graph.input[0].name
    model, same = onnxsim.simplify(model, overwrite_input_shapes={name: [1, *images.shape[1:]]})
    assert same
    if next(o.version for o in model.opset_import if o.domain in ("", "ai.onnx")) < 13:
        model = onnx.version_converter.convert_version(model, 17)
    return onnxsim.quantize_static(model, [{name: image[None]} for image in images], method=method, full_graph=True)


def narrow_last(model, images):
    """The weights of quantize()'s last layer, a Gemm, from -8 to 7: scripts/onnx-nvdla.rb stores those in 4 bits. images: to calibrate with.
    As GPTQ (Frantar et al., 2022) does it: a weight after the other is rounded, and those of the inputs behind it make up for what that changes."""
    constants = {i.name: i for i in model.graph.initializer}
    made_by = {output: node for node in model.graph.node for output in node.output}
    gemm = [node for node in model.graph.node if node.op_type == "Gemm"][-1]
    assert [a.i for a in gemm.attribute if a.name == "transB"] == [1]
    (weight, weight_scale, _), (bias, bias_scale, _) = (made_by[name].input for name in gemm.input[1:])
    value = {name: numpy_helper.to_array(constants[name]) for name in (weight, weight_scale, bias, bias_scale)}
    float_bias = value[bias] * value[bias_scale].astype(np.float64)
    w = value[weight] * value[weight_scale].astype(np.float64).reshape(-1, 1)
    probe = onnx.ModelProto()
    probe.CopyFrom(model)
    probe.graph.output.append(onnx.helper.make_tensor_value_info(gemm.input[0], onnx.TensorProto.FLOAT, None))
    session = onnxruntime.InferenceSession(probe.SerializeToString(), providers=["CPUExecutionProvider"])
    x = np.concatenate([session.run([gemm.input[0]], {model.graph.input[0].name: image[None]})[0] for image in images]).astype(np.float64)
    # The scale of each kernel with the least change of its weights.
    scale, least = np.zeros(len(w)), np.full(len(w), np.inf)
    for part in np.linspace(0.3, 1.05, 31):
        s = part * np.maximum(abs(w).max(1), 1e-9) / 7.5
        change = ((np.clip(np.round(w / s[:, None]), -8, 7) * s[:, None] - w) ** 2).sum(1)
        scale, least = np.where(change < least, s, scale), np.minimum(change, least)
    scale = scale.astype(np.float32)
    products = x.T @ x / len(x)
    products += np.eye(len(products)) * 0.05 * np.trace(products) / len(products)
    order = np.argsort(-np.diag(products))
    upper = np.linalg.cholesky(np.linalg.inv(products[np.ix_(order, order)])).T
    rest, small = w[:, order], np.zeros(w.shape, np.int8)
    for i, of in enumerate(order):
        small[:, of] = np.clip(np.round(rest[:, i] / scale), -8, 7)
        rest[:, i + 1:] -= np.outer((rest[:, i] - small[:, of] * scale) / upper[i, i], upper[i, i + 1:])
    float_bias += (w - small * scale[:, None].astype(np.float64)) @ x.mean(0) # the outputs' means stay
    input_scale = numpy_helper.to_array(constants[made_by[gemm.input[0]].input[1]])
    new = {weight: small.astype(value[weight].dtype), weight_scale: scale.reshape(value[weight_scale].shape),
           bias_scale: (scale * input_scale).astype(np.float32).reshape(value[bias_scale].shape)}
    new[bias] = np.round(float_bias / new[bias_scale]).astype(value[bias].dtype)
    for name, array in new.items():
        constants[name].CopyFrom(numpy_helper.from_array(array, name))
    return model
