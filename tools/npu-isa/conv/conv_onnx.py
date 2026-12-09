"""Build an ONNX graph for one convolution-chain tile."""

import numpy as np


def tile_model(layers, input_channels, output_channels, tile):
    from onnx import TensorProto, helper, numpy_helper

    spatial, padding = tile.signature
    nodes = []
    constants = []
    source = "input"
    for i, (layer, pads) in enumerate(zip(layers, padding)):
        weights, bias, conv = f"weights{i}", f"bias{i}", f"conv{i}"
        constants.append(numpy_helper.from_array(layer.weights.astype(np.float32), weights))
        constants.append(numpy_helper.from_array(layer.bias.astype(np.float32), bias))
        nodes.append(helper.make_node("Conv", [source, weights, bias], [conv],
                                      pads=pads, strides=layer.stride))
        source = conv
        if layer.relu:
            source = f"relu{i}"
            nodes.append(helper.make_node("Relu", [conv], [source]))

    top, left, bottom, right = tile.output
    input_shape = [1, input_channels, *spatial]
    output_shape = [1, output_channels, bottom - top, right - left]
    graph = helper.make_graph(
        nodes, "conv_tile",
        [helper.make_tensor_value_info("input", TensorProto.FLOAT, input_shape)],
        [helper.make_tensor_value_info(source, TensorProto.FLOAT, output_shape)],
        initializer=constants,
    )
    return helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=9)
