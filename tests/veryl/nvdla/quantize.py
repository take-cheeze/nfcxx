# onnxsim's static quantizer as scripts/onnx-nvdla.rb needs it: every tensor of the network in int8 or uint8, a scale for each kernel.
import onnx
import onnx.version_converter
import onnxsim


def quantize(model, images, method="mse"):
    """model: float32, with one input; images: [image][channel][row][column] to calibrate with, of which it takes one at a time"""
    name = model.graph.input[0].name
    model, same = onnxsim.simplify(model, overwrite_input_shapes={name: [1, *images.shape[1:]]})
    assert same
    if next(o.version for o in model.opset_import if o.domain in ("", "ai.onnx")) < 13:
        model = onnx.version_converter.convert_version(model, 17)
    return onnxsim.quantize_static(model, [{name: image[None]} for image in images], method=method, full_graph=True)
