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


def conv_chain(model):
    """Read a static, batch-one ONNX Conv/optional Relu chain for schedule estimation."""
    import onnx

    from conv_schedule import Conv

    graph = model.graph
    initializers = {value.name: value for value in graph.initializer}
    inputs = [value for value in graph.input if value.name not in initializers]
    if len(inputs) != 1 or len(graph.output) != 1:
        raise ValueError("expected one ONNX input and one output")
    (source,) = inputs
    shape = tuple(dim.dim_value for dim in source.type.tensor_type.shape.dim)
    dtype = source.type.tensor_type.elem_type
    if len(shape) != 4 or shape[0] != 1 or min(shape) < 1:
        raise ValueError("expected a static batch-one NCHW input")
    if dtype not in (onnx.TensorProto.FLOAT, onnx.TensorProto.FLOAT16):
        raise ValueError("expected an FP16 or FP32 ONNX input")

    constant_dtype = onnx.helper.tensor_dtype_to_np_dtype(dtype)
    layers = []
    name = source.name
    for node in graph.node:
        if node.domain not in ("", "ai.onnx") or len(node.output) != 1 or not node.input or node.input[0] != name:
            raise ValueError("expected a linear ONNX Conv/Relu chain")
        if node.op_type == "Relu":
            if not layers or layers[-1].relu or len(node.input) != 1 or node.attribute:
                raise ValueError("expected at most one Relu after each Conv")
            layer = layers[-1]
            layers[-1] = Conv(layer.weights, layer.bias, layer.stride, layer.padding, relu=True)
        elif node.op_type == "Conv":
            attrs = {attr.name: onnx.helper.get_attribute_value(attr) for attr in node.attribute}
            if (attrs.keys() - {"auto_pad", "dilations", "group", "kernel_shape", "pads", "strides"}
                    or attrs.get("auto_pad", b"NOTSET") not in (b"NOTSET", b"VALID")
                    or attrs.get("group", 1) != 1 or attrs.get("dilations", [1, 1]) != [1, 1]):
                raise ValueError("expected ungrouped, undilated Conv with explicit padding")
            if not 2 <= len(node.input) <= 3 or node.input[1] not in initializers:
                raise ValueError("expected constant Conv weights and optional bias")
            weights = onnx.numpy_helper.to_array(initializers[node.input[1]])
            if (weights.ndim != 4 or weights.dtype != constant_dtype
                    or tuple(attrs.get("kernel_shape", weights.shape[2:])) != weights.shape[2:]):
                raise ValueError("expected OIHW Conv weights matching the input type and kernel shape")
            bias = np.zeros(weights.shape[0], dtype=weights.dtype)
            if len(node.input) == 3 and node.input[2]:
                if node.input[2] not in initializers:
                    raise ValueError("expected a constant Conv bias")
                bias = onnx.numpy_helper.to_array(initializers[node.input[2]])
            if bias.shape != (weights.shape[0],) or bias.dtype != constant_dtype:
                raise ValueError("expected one Conv bias of the input type per output channel")
            pads = tuple(attrs.get("pads", (0, 0, 0, 0)))
            if attrs.get("auto_pad") == b"VALID" and any(pads):
                raise ValueError("VALID padding cannot be combined with nonzero explicit padding")
            layers.append(Conv(weights, bias, tuple(attrs.get("strides", (1, 1))), pads))
        else:
            raise ValueError(f"unsupported ONNX operator in convolution chain: {node.op_type}")
        name = node.output[0]

    if not layers or name != graph.output[0].name:
        raise ValueError("expected the final layer to produce the ONNX output")
    return shape[1:], layers


def onnxsim_metrics(model):
    """Read the concrete integer metrics in onnxsim's model annotations."""
    keys = ("macs", "flops", "mem_access", "memory_footprint")
    values = {entry.key: entry.value for entry in model.metadata_props}
    metrics = {}
    for key in keys:
        value = values.get(f"onnxsim.{key}", "")
        if value.isascii() and value.isdecimal():
            metrics[key] = int(value)
    return metrics
