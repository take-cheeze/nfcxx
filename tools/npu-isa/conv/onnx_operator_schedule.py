"""Tile a static ONNX matrix operator and execute its tile graphs with OpenVINO."""

from collections import defaultdict, deque
from math import isfinite, sqrt
from operator import index

import numpy as np


OPERATORS = {"MatMul", "Gemm", "Attention"}


class OnnxOperatorPlan:
    def __init__(self, model):
        from onnx import TensorProto, helper, numpy_helper

        graph = model.graph
        if len(graph.node) != 1 or len(graph.output) != 1:
            raise ValueError("expected a single MatMul, Gemm or Attention with one output")
        node = graph.node[0]
        self.op = node.op_type
        if node.domain not in ("", "ai.onnx") or self.op not in OPERATORS or list(node.output) != [graph.output[0].name]:
            raise ValueError("expected a single standard ONNX matrix operator")
        self.attrs = {a.name: helper.get_attribute_value(a) for a in node.attribute}
        initializers = {i.name: i for i in graph.initializer}
        inputs = {i.name: i for i in graph.input}
        names = list(node.input)
        if self.op == "Gemm" and len(names) == 3 and names[-1] == "":
            names.pop()
        if (self.op == "MatMul" and len(names) != 2 or self.op == "Gemm" and len(names) not in (2, 3)
                or self.op == "Attention" and len(names) != 3):
            raise ValueError(f"unsupported {self.op} inputs")
        self.names = names
        self.shapes = {}
        self.constants = {}
        dtype = graph.output[0].type.tensor_type.elem_type
        if dtype not in (TensorProto.FLOAT, TensorProto.FLOAT16):
            raise ValueError("expected FP32 or FP16 tensors")
        self.dtype = helper.tensor_dtype_to_np_dtype(dtype)
        self.elem_type = dtype
        for name in names:
            if name in initializers:
                tensor = initializers[name]
                if name in inputs:
                    raise ValueError("overridable initializers are unsupported")
                shape, elem_type = tuple(tensor.dims), tensor.data_type
                self.constants[name] = numpy_helper.to_array(tensor)
            elif name in inputs:
                tensor = inputs[name].type.tensor_type
                if not tensor.HasField("shape"):
                    raise ValueError("expected static input shapes")
                shape = tuple(d.dim_value for d in tensor.shape.dim)
                elem_type = tensor.elem_type
            else:
                raise ValueError(f"missing operand {name!r}")
            if elem_type != dtype or any(d < 1 for d in shape):
                raise ValueError("expected static shapes and matching input/output types")
            self.shapes[name] = shape

        a, b, *rest = (self.shapes[name] for name in names)
        if self.op == "Attention":
            if self.attrs.keys() - {"scale", "is_causal"} or any(len(s) != 4 for s in (a, b, rest[0])):
                raise ValueError("expected rank-four Attention with optional scale or square causal masking")
            v = rest[0]
            if a[:2] != b[:2] or b[:3] != v[:3] or a[-1] != b[-1]:
                raise ValueError("expected matching Attention batch, heads and contraction dimensions")
            scale = self.attrs.get("scale", 1 / sqrt(a[-1]))
            if not isfinite(scale) or scale <= 0:
                raise ValueError("Attention scale must be finite and positive")
            causal = self.attrs.get("is_causal", 0)
            if causal not in (0, 1) or (causal and a[-2] != b[-2]):
                raise ValueError("causal Attention requires equal query and key lengths")
            self.output_shape = (*a[:-1], v[-1])
        else:
            allowed = {"alpha", "beta", "transA", "transB"} if self.op == "Gemm" else set()
            if self.attrs.keys() - allowed or min(len(a), len(b)) < 2:
                raise ValueError(f"unsupported {self.op} attributes or operand ranks")
            if self.op == "Gemm" and (len(a) != 2 or len(b) != 2
                                      or any(self.attrs.get(t, 0) not in (0, 1) for t in ("transA", "transB"))):
                raise ValueError("expected rank-two Gemm operands with boolean transpose flags")
            m, k = a[-2:][::-1] if self.attrs.get("transA") else a[-2:]
            kb, n = b[-2:][::-1] if self.attrs.get("transB") else b[-2:]
            if k != kb:
                raise ValueError("matrix reduction dimensions must agree")
            self.output_shape = (*np.broadcast_shapes(a[:-2], b[:-2]), m, n)
            if rest and np.broadcast_shapes(rest[0], (m, n)) != (m, n):
                raise ValueError("Gemm bias must broadcast to the output")
        self.input_names = set(self.shapes) - self.constants.keys()

    def tiles(self, tile_shape=None):
        from onnx import TensorProto, helper, numpy_helper

        height, width = self.output_shape[-2:]
        th, tw = (height, width) if tile_shape is None else map(index, tile_shape)
        if min(th, tw) < 1:
            raise ValueError("tile dimensions must be positive")
        th, tw = min(height, th), min(width, tw)
        if self.op == "Attention" and tw != width:
            raise ValueError("Attention tiles must span the full value width")
        groups = defaultdict(list)
        for row in range(0, height, th):
            rows = slice(row, min(row + th, height))
            for col in range(0, width, tw):
                cols = slice(col, min(col + tw, width))
                nodes, inputs, constants, feeds = [], [], [], {}
                operands = []
                for i, original in enumerate(self.names):
                    # Index by operand position: ONNX can use the same tensor for A and B.
                    selection = self._operand_slice(i, rows, cols)
                    name = f"arg{i}"
                    operands.append(name)
                    if original in self.constants:
                        constants.append(numpy_helper.from_array(np.asarray(self.constants[original][selection]), name))
                    else:
                        shape = self.shapes[original]
                        suffix = selection[1:] if selection and selection[0] is Ellipsis else selection
                        split = len(shape) - len(suffix)
                        tile_dims = (*shape[:split], *(len(range(*span.indices(size)))
                                                       for span, size in zip(suffix, shape[split:])))
                        inputs.append(helper.make_tensor_value_info(name, self.elem_type, tile_dims))
                        feeds[name] = (original, selection)

                if self.op == "Attention":
                    q, k, v = operands
                    fp16 = self.dtype == np.float16
                    if fp16:
                        nodes.extend(helper.make_node("Cast", [name], [name + "f"], to=TensorProto.FLOAT)
                                     for name in operands)
                        q, k, v = (name + "f" for name in operands)
                    scale = self.attrs.get("scale", 1 / sqrt(self.shapes[self.names[0]][-1]))
                    constants.append(numpy_helper.from_array(np.asarray(sqrt(scale), dtype=np.float32), "scale"))
                    nodes.extend([
                        helper.make_node("Mul", [q, "scale"], ["qs"]),
                        helper.make_node("Mul", [k, "scale"], ["ks"]),
                        helper.make_node("Transpose", ["ks"], ["kt"], perm=[0, 1, 3, 2]),
                        helper.make_node("MatMul", ["qs", "kt"], ["scores"]),
                    ])
                    scores = "scores"
                    if self.attrs.get("is_causal"):
                        mask = np.arange(height) > np.arange(rows.start, rows.stop)[:, None]
                        constants.append(numpy_helper.from_array(np.where(mask, -np.inf, 0).astype(np.float32), "mask"))
                        nodes.append(helper.make_node("Add", [scores, "mask"], ["masked"]))
                        scores = "masked"
                    nodes.extend([
                        helper.make_node("Softmax", [scores], ["prob"], axis=-1),
                        helper.make_node("MatMul", ["prob", v], ["yf" if fp16 else "y"]),
                    ])
                    if fp16:
                        nodes.append(helper.make_node("Cast", ["yf"], ["y"], to=TensorProto.FLOAT16))
                else:
                    nodes.append(helper.make_node(self.op, operands, ["y"], **self.attrs))
                output = helper.make_tensor_value_info(
                    "y", self.elem_type, (*self.output_shape[:-2], rows.stop - row, cols.stop - col))
                graph = helper.make_graph(nodes, "operator_tile", inputs, [output], initializer=constants)
                model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=9)
                groups[model.SerializeToString()].append((feeds, (..., rows, cols)))
        return (th, tw), groups

    def _operand_slice(self, i, rows, cols):
        full = slice(None)
        if self.op == "Attention":
            return (..., rows, full) if i == 0 else (...,)
        if i == 0:
            return (..., full, rows) if self.attrs.get("transA") else (..., rows, full)
        if i == 1:
            return (..., cols, full) if self.attrs.get("transB") else (..., full, cols)
        shape = self.shapes[self.names[i]]
        return tuple(full if d == 1 else region
                     for d, region in zip(reversed(shape), (cols, rows)))[::-1]


class OnnxOperatorSchedule:
    """Compile static tile graphs to OpenVINO and submit bounded asynchronous requests."""

    def __init__(self, model, *, tile_shape=None, requests=2, device="NPU", core=None):
        import openvino as ov

        self.plan = OnnxOperatorPlan(model)
        self.tile_shape, self.groups = self.plan.tiles(tile_shape)
        self.requests = index(requests)
        if self.requests < 1:
            raise ValueError("requests must be positive")
        core = ov.Core() if core is None else core
        self.compiled = {key: core.compile_model(core.read_model(key), device) for key in self.groups}

    def run(self, inputs):
        if inputs.keys() != self.plan.input_names or any(
            value.shape != self.plan.shapes[name] or value.dtype != self.plan.dtype
            for name, value in inputs.items()
        ):
            raise ValueError("input names, shapes and types must match the scheduled ONNX model")
        output = np.empty(self.plan.output_shape, dtype=self.plan.dtype)
        for key, tiles in self.groups.items():
            free = [self.compiled[key].create_infer_request() for _ in range(min(self.requests, len(tiles)))]
            pending = deque()

            def finish():
                request, region = pending.popleft()
                request.wait()
                output[region] = request.get_output_tensor().data
                free.append(request)

            try:
                for operands, region in tiles:
                    feed = {port: np.array(inputs[name][selection], order="C", copy=True)
                            for port, (name, selection) in operands.items()}
                    if not free:
                        finish()
                    request = free.pop()
                    request.start_async(feed)
                    pending.append((request, region))
                while pending:
                    finish()
            finally:
                while pending:
                    request, _ = pending.popleft()
                    try:
                        request.wait()
                    except Exception:
                        pass
        return output
