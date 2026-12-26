"""Write an OpenVINO IR (v11 xml + weights) from an ONNX model without OpenVINO, for the NPU driver's compiler.

The NPU's Level Zero driver compiles OpenVINO IR (`zenpu.Device.compile`). OpenVINO's ONNX frontend makes that IR from
ONNX; this does the same for the operators our NPU graphs use (the PLaMo 3 layers and head, the int8 convolution and
matmul blocks of `dpu-probes`), following what the frontend emits for each (checked against its IR):

- DequantizeLinear -> Convert -> [Subtract Convert(zero point), when one is given, even 0] -> Multiply by the scale,
  reshaped to broadcast along `axis`; of a constant, the Const stays int8/int4 (the form the compiler keeps compressed).
- QuantizeLinear -> FakeQuantize (levels 256, output range 0..255 or -128..127) -> Convert.
- Sigmoid(x) * x -> Swish; Neg -> Multiply by -1 is left to the compiler (Negative); Identity is dropped.
- Nodes whose inputs are all constants are folded with onnx's reference evaluator, except Cast and DequantizeLinear:
  a weight cast from int8 stays int8 in the IR.

    xml, weights, io = to_ir(onnx.load(path))
    graph = zenpu.Device().compile(xml, weights, build_flags(io))
"""

import numpy as np
import onnx
import onnx.inliner
from onnx import numpy_helper, shape_inference

import lower

# onnx element type -> (IR element_type, port precision, numpy dtype)
TYPES = {1: ("f32", "FP32", np.float32), 2: ("u8", "U8", np.uint8), 3: ("i8", "I8", np.int8),
         4: ("u16", "U16", np.uint16), 5: ("i16", "I16", np.int16), 6: ("i32", "I32", np.int32),
         7: ("i64", "I64", np.int64), 9: ("boolean", "BOOL", np.bool_), 10: ("f16", "FP16", np.float16),
         11: ("f64", "FP64", np.float64), 12: ("u32", "U32", np.uint32), 13: ("u64", "U64", np.uint64),
         21: ("u4", "U4", np.uint8), 22: ("i4", "I4", np.int8)}
NP_TO_ONNX = {np.dtype(np.float32): 1, np.dtype(np.uint8): 2, np.dtype(np.int8): 3, np.dtype(np.int32): 6,
              np.dtype(np.int64): 7, np.dtype(np.bool_): 9, np.dtype(np.float16): 10, np.dtype(np.float64): 11,
              np.dtype(np.uint16): 4, np.dtype(np.int16): 5, np.dtype(np.uint32): 12, np.dtype(np.uint64): 13}
LEGACY_LAYOUT = {0: "**SCALAR**", 1: "C", 2: "NC", 3: "CHW", 4: "NCHW", 5: "NCDHW"}
ELEMENTWISE = {"Add": "Add", "Sub": "Subtract", "Mul": "Multiply", "Div": "Divide", "Pow": "Power", "Max": "Maximum",
               "Min": "Minimum", "Equal": "Equal", "Greater": "Greater", "Less": "Less", "Where": "Select",
               "GreaterOrEqual": "GreaterEqual", "LessOrEqual": "LessEqual", "And": "LogicalAnd", "Or": "LogicalOr",
               "Xor": "LogicalXor"}
UNARY = {"Sqrt": "Sqrt", "Relu": "Relu", "Sigmoid": "Sigmoid", "Tanh": "Tanh", "Exp": "Exp", "Erf": "Erf",
         "Abs": "Abs", "Log": "Log", "Floor": "Floor", "Ceil": "Ceiling", "Sin": "Sin", "Cos": "Cos",
         "Not": "LogicalNot", "Tan": "Tan", "Asin": "Asin", "Acos": "Acos", "Atan": "Atan", "Sinh": "Sinh",
         "Cosh": "Cosh", "Sign": "Sign"}
UNARY3 = {"Asinh": "Asinh", "Acosh": "Acosh", "Atanh": "Atanh"}
UNARY4 = {"HardSwish": "HSwish", "Softplus": "SoftPlus", "Mish": "Mish"}  # opset 4
REDUCE = {"ReduceMean": "ReduceMean", "ReduceSum": "ReduceSum", "ReduceMax": "ReduceMax", "ReduceMin": "ReduceMin",
          "ReduceProd": "ReduceProd", "ReduceL1": "ReduceL1", "ReduceL2": "ReduceL2"}


class Value:
    """An output port: the layer and port that produce it, its shape and its onnx element type."""

    def __init__(self, layer, port, shape, etype):
        self.layer, self.port, self.shape, self.etype = layer, port, tuple(int(d) for d in shape), etype


class Writer:
    def __init__(self):
        self.layers, self.edges, self.weights, self.size = [], [], [], 0  # weights are laid out by prune()

    def add(self, kind, version, data, inputs, outputs, name=None, extra=""):
        """A layer taking `inputs` (Values) and producing `outputs` [(shape, etype, names)]; returns its Values."""
        lid = len(self.layers)
        for port, v in enumerate(inputs):
            self.edges.append((v.layer, v.port, lid, port))
        first_out = len(inputs)
        outs = [Value(lid, first_out + k, s, t) for k, (s, t, _) in enumerate(outputs)]
        self.layers.append(dict(id=lid, name=name or "%s_%d" % (kind, lid), type=kind, version=version, data=data,
                                inputs=[(port, v.shape, v.etype) for port, v in enumerate(inputs)],
                                outputs=[(first_out + k, s, t, names) for k, (s, t, names) in enumerate(outputs)],
                                extra=extra))
        return outs

    def const(self, array, etype=None, name=None, packed=None):
        """A Const layer. `packed` = (shape, bytes) of a 4-bit tensor (two elements a byte, the first in the low half)."""
        if packed is not None:
            shape, raw = packed
        else:
            array = np.asarray(array)
            etype = etype or NP_TO_ONNX[array.dtype]
            shape, raw = array.shape, np.ascontiguousarray(array.astype(TYPES[etype][2])).tobytes()
        data = dict(element_type=TYPES[etype][0], shape=", ".join(str(d) for d in shape), offset=0, size=len(raw))
        v = self.add("Const", "opset1", data, [], [(shape, etype, None)], name)[0]
        self.layers[-1]["raw"] = raw
        return v

    def prune(self):
        """Drop layers no Result depends on (a Sigmoid fused into Swish, a Transpose folded into MatMul) and renumber."""
        feeds = {}
        for f, _, t, _ in self.edges:
            feeds.setdefault(t, []).append(f)
        keep, todo = set(), [l["id"] for l in self.layers if l["type"] == "Result"]
        while todo:
            lid = todo.pop()
            if lid not in keep:
                keep.add(lid)
                todo.extend(feeds.get(lid, []))
        new_id = {old: k for k, old in enumerate(sorted(keep))}
        self.layers = [dict(l, id=new_id[l["id"]]) for l in self.layers if l["id"] in keep]
        self.edges = [(new_id[f], fp, new_id[t], tp) for f, fp, t, tp in self.edges if f in keep and t in keep]
        self.weights, self.size = [], 0
        for l in self.layers:  # the weights of the layers kept, in order
            if "raw" in l:
                l["data"]["offset"] = self.size
                self.weights.append(l["raw"])
                self.size += len(l["raw"])

    def xml(self, rt_info):
        self.prune()
        out = ['<?xml version="1.0"?>', '<net name="onnx_model" version="11">', "\t<layers>"]
        for l in self.layers:
            out.append('\t\t<layer id="%d" name="%s" type="%s" version="%s"%s>' % (
                l["id"], esc(l["name"]), l["type"], l["version"], l["extra"]))
            if l["data"]:
                out.append("\t\t\t<data %s />" % " ".join('%s="%s"' % (k, esc(str(v))) for k, v in l["data"].items()))
            for tag, ports in (("input", l["inputs"]), ("output", l["outputs"])):
                if not ports:
                    continue
                out.append("\t\t\t<%s>" % tag)
                for p in ports:
                    port, shape, etype = p[:3]
                    names = p[3] if len(p) > 3 and p[3] else None
                    out.append('\t\t\t\t<port id="%d" precision="%s"%s>' % (
                        port, TYPES[etype][1], (' names="%s"' % esc(names)) if names else ""))
                    out.extend("\t\t\t\t\t<dim>%d</dim>" % d for d in shape)
                    out.append("\t\t\t\t</port>")
                out.append("\t\t\t</%s>" % tag)
            out.append("\t\t</layer>")
        out.append("\t</layers>")
        out.append("\t<edges>")
        out.extend('\t\t<edge from-layer="%d" from-port="%d" to-layer="%d" to-port="%d" />' % e for e in self.edges)
        out.append("\t</edges>")
        out.append("\t<rt_info>")
        out.extend('\t\t<%s value="%s" />' % (k, v) for k, v in rt_info.items())
        out.append("\t</rt_info>")
        out.append("</net>")
        return "\n".join(out) + "\n"


def esc(s):
    return s.replace("&", "&amp;").replace('"', "&quot;").replace("<", "&lt;").replace(">", "&gt;")


def flag(attrs, name):
    return "true" if attrs.get(name, 0) else "false"


def attrs_of(node):
    return {a.name: onnx.helper.get_attribute_value(a) for a in node.attribute}


def fold(node, values, opset):
    """Evaluate a node whose inputs are all constants."""
    from onnx.reference import ReferenceEvaluator

    ins = [n for n in node.input if n]
    graph = onnx.helper.make_graph(
        [node], "fold", [onnx.helper.make_tensor_value_info(n, NP_TO_ONNX.get(values[n].dtype, 1), values[n].shape)
                         for n in ins], [onnx.helper.make_tensor_value_info(n, 0, None) for n in node.output])
    model = onnx.helper.make_model(graph, opset_imports=[onnx.helper.make_opsetid("", opset)])
    res = ReferenceEvaluator(model).run(None, {n: values[n] for n in ins})
    return dict(zip(node.output, res))


def dequantized(node, consts):
    """The float32 values of a DequantizeLinear of constants (not a blocked one)."""
    a = attrs_of(node)
    if a.get("block_size", 0):
        raise NotImplementedError("a blocked DequantizeLinear as plain values")
    x, scale, *zero = (consts[n] for n in node.input if n)
    if scale.ndim and scale.size > 1:
        along = [1] * x.ndim
        along[a.get("axis", 1) % x.ndim] = -1
        scale, zero = scale.reshape(along), [z.reshape(along) for z in zero]
    elif scale.ndim:
        scale, zero = scale.reshape(()), [z.reshape(()) for z in zero]
    return ((x.astype(np.int32) - (zero[0].astype(np.int32) if zero else 0)) * scale).astype(np.float32)


def resized(node, eye, scale, size, opset, roi=None):
    """The [out, in] matrix of a Resize along the first axis of [in, in]."""
    from onnx.reference import ReferenceEvaluator
    n = len(eye)
    g = onnx.helper.make_graph([node], "resize", [onnx.helper.make_tensor_value_info("eye", 1, [n, n])], [
        onnx.helper.make_tensor_value_info("out", 1, None)], [
        numpy_helper.from_array(np.float32([1 if scale is None else scale, 1]), "scales"),
        numpy_helper.from_array(np.int64([size, n]), "sizes")] + (
            [] if roi is None else [numpy_helper.from_array(np.float32(roi), "roi")]))
    return ReferenceEvaluator(onnx.helper.make_model(g, opset_imports=[onnx.helper.make_opsetid("", max(opset, 19))])).run(
        None, {"eye": eye})[0]


def simplify(model, dims=None):
    """The model with every shape a number and every constant computed: symbolic dimensions take their value in `dims`
    (1 when absent, a batch as a rule), an input named there becomes a constant of that value
    or gets that shape, Shape and nodes of constants alone are folded, and `lower` writes the operators the IR
    does not have as others, until nothing changes."""
    model = lower.current(onnx.inliner.inline_local_functions(onnx.ModelProto.FromString(model.SerializeToString())))
    g = model.graph
    init_names, symbolic = {i.name for i in g.initializer}, False
    for i in [i for i in g.input if i.name in (dims or {}) and i.name not in init_names]:
        t = i.type.tensor_type
        if isinstance(dims[i.name], (list, tuple)):
            i.type.CopyFrom(onnx.helper.make_tensor_type_proto(t.elem_type, dims[i.name]))
            symbolic = True
            continue
        g.initializer.append(numpy_helper.from_array(np.full([max(d.dim_value, 1) for d in t.shape.dim], dims[i.name],
                                                             TYPES[t.elem_type][2]), i.name))
        init_names.add(i.name)
        g.input.remove(i)
    for vi in g.input:
        if vi.name not in init_names:
            for d in vi.type.tensor_type.shape.dim:
                if not d.HasField("dim_value") or d.dim_value <= 0:
                    d.dim_value, symbolic = (dims or {}).get(d.dim_param, 1), True
    opset = next(o.version for o in model.opset_import if o.domain in ("", "ai.onnx"))
    if symbolic:  # the shapes written in the file may name the dimension
        del g.value_info[:]
        for vi in g.output:
            vi.type.tensor_type.ClearField("shape")
    consts = {i.name: numpy_helper.to_array(i) for i in g.initializer if i.data_type not in (21, 22)}
    while True:
        inferred = shape_inference.infer_shapes(lower.outline(model), data_prop=True).graph
        shapes = {vi.name: [d.dim_value if d.HasField("dim_value") else -1 for d in vi.type.tensor_type.shape.dim]
                  for vi in list(inferred.input) + list(inferred.value_info) + list(inferred.output)
                  if vi.type.tensor_type.HasField("shape")}
        types = {vi.name: vi.type.tensor_type.elem_type for vi in list(inferred.input) + list(inferred.value_info) + list(
            inferred.output)}
        shapes.update((k, list(v.shape)) for k, v in consts.items())
        kept, new = [], {}
        for n in g.node:
            before = len(new)
            if n.op_type == "Shape" and -1 not in shapes.get(n.input[0], [-1]):
                a = attrs_of(n)
                new[n.output[0]] = np.asarray(shapes[n.input[0]][a.get("start", 0):a.get("end", None)], np.int64)
            elif n.op_type == "Constant":
                a = attrs_of(n)
                kind = next(iter(a))
                if kind not in CONSTANT_TYPES and kind != "value":
                    raise NotImplementedError("Constant with %s" % kind)
                new[n.output[0]] = numpy_helper.to_array(a[kind]) if kind == "value" else np.asarray(
                    a[kind], CONSTANT_TYPES[kind])
            elif n.op_type not in ("DequantizeLinear", "Cast") + RANDOM and n.input and all(
                    not i or i in consts for i in n.input) and not any(x.type in (5, 10) for x in n.attribute):
                new.update((k, np.asarray(v)) for k, v in fold(n, consts, opset).items() if k)
            elif n.op_type == "Cast" and n.input[0] in consts and (n.attribute[0].i in (6, 7) or consts[
                    n.input[0]].dtype.kind in "ib" and consts[n.input[0]].dtype.itemsize > 1):  # not an int8 weight's
                new.update(fold(n, consts, opset))
            else:
                kept.append(n)
            if len(new) > before:  # for the nodes after it, which this pass can fold too
                consts.update((o, np.asarray(new[o])) for o in n.output if o in new)
        if not new:
            try:
                simpler = lower.lower(g.node, opset, shapes, types, consts, {o.name for o in g.output})
            except lower.NewerOpset as e:
                return simplify(lower.current(model, *e.args, *e.args), dims)
            if simpler is None:
                break
            kept, new = simpler
        consts.update(new)
        g.initializer.extend(numpy_helper.from_array(v, k) for k, v in new.items())
        del g.node[:]
        g.node.extend(kept)
    read = {i for n in g.node for i in lower.reads(n)} | {o.name for o in g.output}
    for i in [i for i in g.input if i.name not in read]:  # an empty past, a mask that only gave a shape
        g.input.remove(i)
    return model


RANDOM = ("RandomNormal", "RandomUniform", "RandomNormalLike", "RandomUniformLike", "Multinomial", "Bernoulli")
CONSTANT_TYPES = {"value_float": np.float32, "value_floats": np.float32, "value_int": np.int64, "value_ints": np.int64}
PRECISION_NAMES = {"FP32": 1, "U8": 2, "I8": 3, "FP16": 10, "I32": 6, "I64": 7}


def to_ir(model, input_precision=None, output_precision=None):
    """Returns (xml text, weights bytes, io) where io lists ((name, onnx type, shape) of inputs, then of outputs).

    `input_precision` / `output_precision` ("U8", "FP16", ... or an onnx element type) set every input's / output's
    element type with a Convert next to it, as compile_tool's -ip / -op (OpenVINO's PrePostProcessor) do."""
    ip = PRECISION_NAMES.get(input_precision, input_precision)
    op_ = PRECISION_NAMES.get(output_precision, output_precision)
    opset = next(o.version for o in model.opset_import if o.domain in ("", "ai.onnx"))
    inferred = shape_inference.infer_shapes(model, data_prop=True)
    g = inferred.graph
    shapes = {}
    for vi in list(g.input) + list(g.value_info) + list(g.output):
        t = vi.type.tensor_type
        shapes[vi.name] = ([d.dim_value for d in t.shape.dim], t.elem_type)

    w = Writer()
    vals = {}  # onnx name -> Value
    consts = {}  # onnx name -> numpy array (constant)
    packed = {}  # onnx name -> (etype, shape, packed bytes) of 4-bit initializers
    for init in g.initializer:
        if init.data_type in (21, 22):
            dims = tuple(init.dims)
            raw = init.raw_data if init.HasField("raw_data") else bytes(np.asarray(init.int32_data, np.uint8))
            packed[init.name] = (init.data_type, dims, raw)
        else:
            consts[init.name] = numpy_helper.to_array(init)
    init_names = {i.name for i in g.initializer}
    for inp in g.input:
        if inp.name in init_names:
            continue
        shape, etype = shapes[inp.name]
        ptype = ip or etype
        v = w.add("Parameter", "opset1", dict(shape=",".join(map(str, shape)), element_type=TYPES[ptype][0]), [],
                  [(shape, ptype, inp.name)], inp.name)[0]
        if ptype != etype:
            v = w.add("Convert", "opset1", dict(destination_type=TYPES[etype][0]), [v], [(shape, etype, None)])[0]
        vals[inp.name] = v

    def value(name):
        """The Value of an onnx tensor, emitting a Const the first time a constant is used."""
        if name not in vals:
            if name in packed:
                etype, dims, raw = packed[name]
                vals[name] = w.const(None, etype, name, packed=(dims, raw))
            else:
                vals[name] = w.const(consts[name], name=name)
        return vals[name]

    def const(array, etype=None):
        return w.const(np.asarray(array), etype)

    def out(node, k=0):
        name = node.output[k]
        shape, etype = shapes[name]
        return (shape, etype, name)

    def emit(node, kind, version, data, inputs, nouts=1, extra_outs=None):
        outs = extra_outs or [out(node, k) for k in range(nouts)]
        res = w.add(kind, version, data, inputs, outs, node.output[0] if nouts == 1 else node.name or node.output[0])
        for k, v in enumerate(res):
            vals[node.output[k]] = v
        return res

    def i64(xs):
        return const(np.asarray(xs, np.int64))

    # identical nodes on identical inputs (PLaMo gathers the RoPE tables once for q and once for k) become one
    seen, rename, kept = {}, {}, []
    for n in g.node:
        n.input[:] = [rename.get(i, i) for i in n.input]
        key = (n.op_type, n.domain, tuple(n.input), tuple(a.SerializeToString() for a in n.attribute))
        if key in seen and n.op_type != "Constant":
            rename.update(zip(n.output, seen[key].output))
            continue
        seen[key] = n
        kept.append(n)
    outputs = {o.name for o in g.output}
    if any(o in rename for o in outputs):
        raise NotImplementedError("a graph output duplicates another tensor")
    del g.node[:]
    g.node.extend(kept)

    # Sigmoid(x) * x -> Swish(x), as the frontend does
    producers = {o: n for n in g.node for o in n.output}
    swish = {}
    for n in g.node:
        if n.op_type == "Mul":
            for a, b in ((0, 1), (1, 0)):
                p = producers.get(n.input[a])
                if p is not None and p.op_type == "Sigmoid" and p.input[0] == n.input[b]:
                    swish[n.output[0]] = n.input[b]
    aliases = {}

    def broadcast_shape(param_shape, axis, rank):
        """Shape that broadcasts a per-axis scale or zero point (1-D, length param_shape[0]) along `axis`; one already of
        the tensor's rank is kept."""
        if not param_shape:
            return ()
        if len(param_shape) == rank:
            return tuple(param_shape)
        s = [1] * rank
        s[axis % rank] = param_shape[0]
        return tuple(s)

    def dequantize(node, a, ins):
        x = ins[0]
        xshape, xtype = shapes[x] if x in shapes else (None, None)
        if x in packed:
            etype, dims, _ = packed[x]
            xshape = list(dims)
        elif x in consts:
            xshape = list(consts[x].shape)
        rank = len(xshape)
        axis = a.get("axis", 1)
        scale = consts[ins[1]]
        zp = consts[ins[2]] if len(ins) > 2 and ins[2] and ins[2] in consts else None
        cv = w.add("Convert", "opset1", dict(destination_type="f32"), [value(x)], [(xshape, 1, None)])[0]
        block = a.get("block_size", 0)
        if block and block == xshape[axis % rank] and scale.ndim == rank:
            block = 0  # one block along the axis: per-column, the form the compiler keeps packed
        if block:  # blocked (opset 21): split `axis` into (blocks, block) and broadcast the parameters over the block
            ax = axis % rank
            split = xshape[:ax] + [xshape[ax] // block, block] + xshape[ax + 1:]

            def blocked(p):
                return p.reshape(list(p.shape[:ax + 1]) + [1] + list(p.shape[ax + 1:]))

            cv = w.add("Reshape", "opset1", dict(special_zero="false"), [cv, const(np.asarray(split, np.int64))],
                       [(split, 1, None)])[0]
            scale = blocked(scale)
            zp = None if zp is None else blocked(zp)
            full, rank = xshape, rank + 1
            xshape = split
        if zp is not None:  # the frontend subtracts a given zero point even when it is 0, in its own type
            zc = const(zp.reshape(broadcast_shape(list(zp.shape), axis, rank)))
            zc = w.add("Convert", "opset1", dict(destination_type="f32"), [zc], [(zc.shape, 1, None)])[0]
            cv = w.add("Subtract", "opset1", dict(auto_broadcast="numpy"), [cv, zc], [(xshape, 1, None)])[0]
        sc = const(scale.astype(np.float32).reshape(broadcast_shape(list(scale.shape), axis, rank)))
        if block:
            res = w.add("Multiply", "opset1", dict(auto_broadcast="numpy"), [cv, sc], [(xshape, 1, None)])[0]
            res = w.add("Reshape", "opset1", dict(special_zero="false"), [res, const(np.asarray(full, np.int64))],
                        [(full, 1, node.output[0])], node.output[0])[0]
        else:
            res = w.add("Multiply", "opset1", dict(auto_broadcast="numpy"), [cv, sc], [(xshape, 1, node.output[0])],
                        node.output[0])[0]
        vals[node.output[0]] = res

    def quantize(node, a, ins):
        x = ins[0]
        xshape = shapes[x][0]
        rank = len(xshape)
        axis = a.get("axis", 1)
        scale = consts[ins[1]].astype(np.float64)
        zp = consts[ins[2]] if len(ins) > 2 and ins[2] else np.uint8(0)
        etype = NP_TO_ONNX[np.asarray(zp).dtype]
        qmin, qmax = (0, 255) if etype == 2 else (-128, 127)
        zpf = np.asarray(zp).astype(np.float64)
        bshape = broadcast_shape(list(scale.shape), axis, rank) if scale.ndim else ()
        il = const(((qmin - zpf) * scale).astype(np.float32).reshape(bshape))
        ih = const(((qmax - zpf) * scale).astype(np.float32).reshape(bshape))
        ol, oh = const(np.float32(qmin)), const(np.float32(qmax))
        fq = w.add("FakeQuantize", "opset1", dict(levels=256, auto_broadcast="numpy"), [value(x), il, ih, ol, oh],
                   [(xshape, 1, None)])[0]
        res = w.add("Convert", "opset1", dict(destination_type=TYPES[etype][0]), [fq],
                    [(xshape, etype, node.output[0])], node.output[0])[0]
        vals[node.output[0]] = res

    def conv(node, a, ins):
        wshape = list(shapes[ins[1]][0]) if ins[1] in shapes else list(consts[ins[1]].shape)
        k = len(wshape) - 2
        begin, end = spatial(node, a, shapes[ins[0]][0][2:] if ins[0] in shapes else [], wshape[2:])
        data = dict(strides=",".join(map(str, a.get("strides", [1] * k))),
                    dilations=",".join(map(str, a.get("dilations", [1] * k))),
                    pads_begin=",".join(map(str, begin)), pads_end=",".join(map(str, end)), auto_pad="explicit")
        group = a.get("group", 1)
        oshape, otype = shapes[node.output[0]]
        has_bias = len(ins) > 2 and ins[2]
        name = node.output[0] + ("/conv" if has_bias else "")
        names = None if has_bias else node.output[0]
        if group == 1:
            c = w.add("Convolution", "opset1", data, [value(ins[0]), value(ins[1])], [(oshape, otype, names)], name)[0]
        else:
            gw = [group, wshape[0] // group] + wshape[1:]
            r = w.add("Reshape", "opset1", dict(special_zero="false"), [value(ins[1]), i64(gw)], [(gw, 1, None)])[0]
            c = w.add("GroupConvolution", "opset1", data, [value(ins[0]), r], [(oshape, otype, names)], name)[0]
        if has_bias:
            b = consts[ins[2]] if ins[2] in consts else None
            bshape = [1, wshape[0]] + [1] * k
            bias = const(b.reshape(bshape)) if b is not None else w.add(
                "Reshape", "opset1", dict(special_zero="false"), [value(ins[2]), i64(bshape)], [(bshape, 1, None)])[0]
            c = w.add("Add", "opset1", dict(auto_broadcast="numpy"), [c, bias], [(oshape, otype, node.output[0])],
                      node.output[0])[0]
        vals[node.output[0]] = c

    def constant(name):
        """A constant's values, a dequantized one's too."""
        if name not in consts and name in producers and producers[name].op_type == "DequantizeLinear":
            return dequantized(producers[name], consts)
        return consts[name]

    def spatial(node, a, size, kernel):
        """(pads before, pads after) of a pool or convolution, `auto_pad` resolved."""
        k = len(kernel)
        auto = a.get("auto_pad", b"NOTSET").decode()
        if auto in ("NOTSET", "VALID"):
            pads = a.get("pads", [0] * 2 * k) if auto == "NOTSET" else [0] * 2 * k
            return list(pads[:k]), list(pads[k:])
        total = [max(0, (-(-n // s) - 1) * s + (f - 1) * d + 1 - n) for n, s, f, d in zip(
            size, a.get("strides", [1] * k), kernel, a.get("dilations", [1] * k))]
        less, more = [t // 2 for t in total], [t - t // 2 for t in total]
        return (less, more) if auto == "SAME_UPPER" else (more, less)

    def pool(node, a, ins):
        kernel = a["kernel_shape"]
        k = len(kernel)
        if len([n for n in node.output if n]) > 1:
            raise NotImplementedError("%s with indices" % node.op_type)
        begin, end = spatial(node, a, shapes[ins[0]][0][2:], kernel)
        data = dict(strides=",".join(map(str, a.get("strides", [1] * k))), pads_begin=",".join(map(str, begin)),
                    pads_end=",".join(map(str, end)), kernel=",".join(map(str, kernel)),
                    rounding_type="ceil" if a.get("ceil_mode", 0) else "floor", auto_pad="explicit")
        if any(d != 1 for d in a.get("dilations", [1])):  # of a MaxPool: lower.py writes the average's
            data.update(dilations=",".join(map(str, a["dilations"])), index_element_type="i64", axis=0)
            shape, etype = shapes[node.output[0]]
            y = w.add("MaxPool", "opset8", data, [value(ins[0])], [(shape, etype, node.output[0]), (shape, 7, None)],
                      node.output[0])[0]
            vals[node.output[0]] = y
            return
        padded = any(begin) or any(end)
        if node.op_type == "AveragePool":
            (ishape, _), (shape, etype) = shapes[ins[0]], shapes[node.output[0]]
            counted, last = a.get("count_include_pad", 0), list(end)
            if a.get("ceil_mode", 0):  # its last windows reach past the end: as pads, which never count
                last = [(o - 1) * s + f - n - b for o, s, f, n, b in zip(
                    shape[2:], a.get("strides", [1] * k), kernel, ishape[2:], begin)]
                padded = padded or any(v > 0 for v in last)
            over = any(v > e for v, e in zip(last, end))
            if over:
                data.update(pads_end=",".join(str(max(v, e)) for v, e in zip(last, end)), rounding_type="floor")
            data["exclude-pad"] = "false" if counted or padded else "true"
            if padded and (over or not counted):  # the driver divides by the whole window all the same
                y = w.add("AvgPool", "opset1", data, [value(ins[0])], [(shape, etype, None)])[0]
                share = np.ones([1, 1] + [1] * k)
                for d in range(k):
                    at = np.arange(shape[2 + d]) * a.get("strides", [1] * k)[d] - begin[d]
                    inside = np.minimum(at + kernel[d], ishape[2 + d] + (end[d] if counted else 0)) - np.maximum(
                        at, -begin[d] if counted else 0)
                    share = share * (kernel[d] / inside).reshape([-1 if m == 2 + d else 1 for m in range(2 + k)])
                emit(node, "Multiply", "opset1", dict(auto_broadcast="numpy"), [y, const(share.astype(TYPES[etype][2]))])
                return
        emit(node, "MaxPool" if node.op_type == "MaxPool" else "AvgPool", "opset1", data, [value(ins[0])])

    def gemm(node, a, ins):
        shape, etype = shapes[node.output[0]]
        dtype = TYPES[etype][2]
        steps = [lambda _: w.add("MatMul", "opset1", dict(transpose_a="true" if a.get("transA", 0) else "false",
                                                         transpose_b="true" if a.get("transB", 0) else "false"),
                                 [value(ins[0]), value(ins[1])], [(shape, etype, None)])[0]]
        if a.get("alpha", 1.0) != 1.0:
            steps.append(lambda y: w.add("Multiply", "opset1", dict(auto_broadcast="numpy"),
                                         [y, const(dtype(a["alpha"]))], [(shape, etype, None)])[0])
        if len(ins) > 2 and ins[2]:
            def bias(y):
                c, beta = value(ins[2]), a.get("beta", 1.0)
                if beta != 1.0:
                    c = w.add("Multiply", "opset1", dict(auto_broadcast="numpy"), [c, const(dtype(beta))],
                              [(c.shape, etype, None)])[0]
                return w.add("Add", "opset1", dict(auto_broadcast="numpy"), [y, c], [(shape, etype, None)])[0]
            steps.append(bias)
        y = None
        for step in steps:
            y = step(y)
        rename_output(y, node.output[0])

    def rename_output(y, name):
        layer = w.layers[y.layer]
        layer["outputs"] = [(q, t, e, name) for q, t, e, _ in layer["outputs"]]
        layer["name"] = name
        vals[name] = y

    def resize(node, a, ins):
        mode = a.get("mode", b"nearest").decode()
        coord = a.get("coordinate_transformation_mode", b"half_pixel").decode()
        near = a.get("nearest_mode", b"round_prefer_floor").decode()
        (ishape, _), (oshape, _) = shapes[ins[0]], shapes[node.output[0]]
        axes = [k for k in range(len(ishape)) if ishape[k] != oshape[k]] or [len(ishape) - 1]
        crop = coord == "tf_crop_and_resize"
        named = [k % len(ishape) for k in a.pop("axes", range(len(ishape)))]
        if crop:
            axes = named
        given = consts[ins[2]] if len(ins) > 2 and ins[2] and consts[ins[2]].size else None
        if given is not None:
            given = dict(zip(named, given))
        elif a.pop("keep_aspect_ratio_policy", b"stretch") != b"stretch":  # one scale for all, which the sizes round
            sizes = dict(zip(named, consts[ins[3]]))
            choose = min if attrs_of(node)["keep_aspect_ratio_policy"] == b"not_larger" else max
            given = dict.fromkeys(named, choose(sizes[k] / ishape[k] for k in named))
        scales = [float(given[k]) if given is not None else oshape[k] / ishape[k] for k in axes]
        if crop or mode == "cubic" or a.get("antialias", 0) or coord == "align_corners" or len(ishape) != 4 or axes[0] < 2 or any(
                v < 1 or v != int(v) for v in scales):
            # the driver's Interpolate is right for whole upscales alone and gives garbage without an error otherwise: a
            # matrix an axis, from the resize of the identity
            y, etype = value(ins[0]), shapes[ins[0]][1]
            shape, inside, beyond = list(ishape), np.ones(()), a.pop("extrapolation_value", 0.0)
            roi = consts[ins[1]] if crop else None
            for axis, scale in zip(axes, scales):
                n = ishape[axis]
                attrs = {k: v for k, v in a.items()}
                part = None if roi is None else [roi[named.index(axis)], 0, roi[len(named) + named.index(axis)], 1]
                one = onnx.helper.make_node("Resize", ["eye", "" if roi is None else "roi", "scales" if given is not None else "",
                                                       "" if given is not None else "sizes"], ["out"], **attrs)
                k = resized(one, np.eye(n, dtype=np.float32), scale if given is not None else None, oshape[axis], opset, part)
                inside = inside * (np.abs(k).sum(1) > 0).reshape([-1 if d == axis else 1 for d in range(len(shape))])
                shape[axis] = oshape[axis]
                y = matrix(y, k.astype(TYPES[etype][2]), axis, shape, etype)
            if beyond and not inside.all():
                y = w.add("Add", "opset1", dict(auto_broadcast="numpy"), [y, const((beyond * (1 - inside)).astype(
                    TYPES[etype][2]))], [(shape, etype, None)])[0]
            rename_output(y, node.output[0])
            return
        data = dict(mode="linear_onnx" if mode == "linear" else mode, shape_calculation_mode="sizes" if given is None else "scales",
                    coordinate_transformation_mode=coord, nearest_mode=near, antialias="false", pads_begin="0", pads_end="0",
                    cube_coeff=-0.75)
        emit(node, "Interpolate", "opset4", data, [value(ins[0]), i64([oshape[k] for k in axes]),
                                                  const(np.asarray(scales, np.float32)), i64(axes)])

    def matrix(y, k, axis, shape, etype):
        """`k` [out, in] times `y` along `axis`, by a MatMul on the last two axes."""
        rank = len(shape)
        if axis == rank - 1:
            return w.add("MatMul", "opset1", dict(transpose_a="false", transpose_b="false"), [y, const(k.T)],
                         [(shape, etype, None)])[0]
        if axis == rank - 2:
            return w.add("MatMul", "opset1", dict(transpose_a="false", transpose_b="false"), [const(k), y],
                         [(shape, etype, None)])[0]
        perm = [d for d in range(rank) if d != axis] + [axis]
        turned = [shape[d] if d != axis else k.shape[1] for d in perm]
        y = w.add("Transpose", "opset1", {}, [y, i64(perm)], [(turned, etype, None)])[0]
        y = matrix(y, k, rank - 1, turned[:-1] + [k.shape[0]], etype)
        return w.add("Transpose", "opset1", {}, [y, i64(np.argsort(perm))], [(shape, etype, None)])[0]

    def deconv(node, a, ins):
        wshape = list(consts[ins[1]].shape) if ins[1] in consts else list(shapes[ins[1]][0])
        k, group = len(wshape) - 2, a.get("group", 1)
        if a.get("auto_pad", b"NOTSET") not in (b"NOTSET", b"VALID") or "output_shape" in a:
            raise NotImplementedError("ConvTranspose with auto_pad or output_shape")
        pads = a.get("pads", [0] * 2 * k)
        data = dict(strides=",".join(map(str, a.get("strides", [1] * k))),
                    dilations=",".join(map(str, a.get("dilations", [1] * k))), pads_begin=",".join(map(str, pads[:k])),
                    pads_end=",".join(map(str, pads[k:])), auto_pad="explicit",
                    output_padding=",".join(map(str, a.get("output_padding", [0] * k))))
        shape, etype = shapes[node.output[0]]
        kernel, kind = value(ins[1]), "ConvolutionBackpropData"
        if group > 1:
            gw = [group, wshape[0] // group] + wshape[1:]
            kernel = w.add("Reshape", "opset1", dict(special_zero="false"), [kernel, i64(gw)], [(gw, etype, None)])[0]
            kind = "GroupConvolutionBackpropData"
        y = w.add(kind, "opset1", data, [value(ins[0]), kernel], [(shape, etype, None)])[0]
        if len(ins) > 2 and ins[2]:
            bias = const(consts[ins[2]].reshape([1, -1] + [1] * k))
            y = w.add("Add", "opset1", dict(auto_broadcast="numpy"), [y, bias], [(shape, etype, None)])[0]
        rename_output(y, node.output[0])

    def recurrent(node, a, ins):
        (steps, batch, _), etype = shapes[ins[0]]
        hidden, way = a["hidden_size"], a.get("direction", b"forward").decode()
        dirs, lstm = 2 if way == "bidirectional" else 1, node.op_type == "LSTM"
        ins = ins + [""] * (8 - len(ins))
        gates = 4 if lstm else 3
        swap = lambda v, perm, shape: w.add("Transpose", "opset1", {}, [v, i64(perm)], [(shape, etype, None)])[0]  # noqa: E731
        x = swap(value(ins[0]), [1, 0, 2], [batch, steps, shapes[ins[0]][0][2]])
        states = [swap(value(n), [1, 0, 2], [batch, dirs, hidden]) if n else const(
            np.zeros((batch, dirs, hidden), np.float32)) for n in ins[5:7 if lstm else 6]]
        k, rec = constant(ins[1]), constant(ins[2])
        b = constant(ins[3]) if ins[3] else np.zeros((dirs, 2 * gates * hidden), np.float32)
        both = b.reshape(dirs, 2, gates, hidden)
        if lstm:  # ONNX's gates i o f c, the IR's f i c o
            order = [2, 0, 3, 1]
            k, rec = (v.reshape(dirs, gates, hidden, -1)[:, order].reshape(v.shape) for v in (k, rec))
            both = both[:, :, order]
        bias = both.sum(1).reshape(dirs, -1)
        data = dict(hidden_size=hidden, direction=way, activations="sigmoid,tanh,tanh" if lstm else "sigmoid,tanh",
                    activations_alpha="", activations_beta="", clip=0.0)
        if not lstm:
            data["linear_before_reset"] = flag(a, "linear_before_reset")
            if a.get("linear_before_reset", 0):
                bias = np.concatenate([both[:, :, :2].sum(1).reshape(dirs, -1), both[:, 0, 2], both[:, 1, 2]], 1)
        outs = [([batch, dirs, steps, hidden], etype, None)] + [([batch, dirs, hidden], etype, None)] * (2 if lstm else 1)
        res = w.add("LSTMSequence" if lstm else "GRUSequence", "opset5", data,
                    [x] + states + [const(np.full(batch, steps, np.int64)), const(k), const(rec), const(bias)], outs)
        for name, v, perm in zip(node.output, res, ([2, 1, 0, 3], [1, 0, 2], [1, 0, 2])):
            if name:
                shape, _ = shapes[name]
                y = w.add("Transpose", "opset1", {}, [v, i64(perm)], [(shape, etype, name)], name)[0]
                vals[name] = y

    for node in g.node:
        node.input[:] = [aliases.get(n, n) for n in node.input]
        a = attrs_of(node)
        op = node.op_type
        ins = [n for n in node.input]
        if op == "Identity":
            aliases[node.output[0]] = ins[0]
            if ins[0] in consts:
                consts[node.output[0]] = consts[ins[0]]
            continue
        if op == "Constant":
            consts[node.output[0]] = numpy_helper.to_array(a["value"]) if "value" in a else np.asarray(
                a.get("value_float", a.get("value_int")))
            continue
        if all((not n) or n in consts for n in ins) and op not in ("DequantizeLinear", "Cast"):
            consts.update(fold(node, consts, opset))
            continue
        if node.output[0] in swish:
            emit(node, "Swish", "opset4", {}, [value(swish[node.output[0]])])
            continue
        if op in ELEMENTWISE:
            data = dict(auto_broadcast="numpy")
            if op == "Div":
                data["m_pythondiv"] = "true"
            emit(node, ELEMENTWISE[op], "opset1", data, [value(n) for n in ins])
        elif op in UNARY:
            emit(node, UNARY[op], "opset1", {}, [value(ins[0])])
        elif op == "Neg":
            xshape, xtype = shapes[ins[0]]
            emit(node, "Multiply", "opset1", dict(auto_broadcast="numpy"),  # -1 of the input's type (fp16 for fp16)
                 [value(ins[0]), const(np.full([1] * len(xshape), -1, TYPES[xtype][2]))])
        elif op == "MatMul":
            flags, srcs = [], []
            for n in ins:
                p = producers.get(n)
                perm = attrs_of(p).get("perm") if p is not None and p.op_type == "Transpose" else None
                swaps = perm is not None and len(perm) >= 2 and list(perm) == list(range(len(perm) - 2)) + [
                    len(perm) - 1, len(perm) - 2]
                flags.append("true" if swaps else "false")
                srcs.append(value(aliases.get(p.input[0], p.input[0]) if swaps else n))
            emit(node, "MatMul", "opset1", dict(transpose_a=flags[0], transpose_b=flags[1]), srcs)
        elif op == "Cast":
            emit(node, "Convert", "opset1", dict(destination_type=TYPES[a["to"]][0]), [value(ins[0])])
        elif op in REDUCE:
            axes = a.get("axes") if "axes" in a else (consts[ins[1]].tolist() if len(ins) > 1 and ins[1] else None)
            if axes is None:
                if a.get("noop_with_empty_axes", 0):
                    raise NotImplementedError("%s without axes as a copy" % op)
                axes = list(range(len(shapes[ins[0]][0])))
            emit(node, REDUCE[op], "opset4" if op in ("ReduceL1", "ReduceL2") else "opset1",
                 dict(keep_dims="true" if a.get("keepdims", 1) else "false"), [value(ins[0]), i64(axes)])
        elif op == "Gelu":
            approx = a.get("approximate", b"none")
            approx = approx.decode() if isinstance(approx, bytes) else approx
            emit(node, "Gelu", "opset7", dict(approximation_mode="TANH" if approx == "tanh" else "ERF"), [value(ins[0])])
        elif op == "LayerNormalization":
            shape, etype = shapes[ins[0]]
            axis = a.get("axis", -1) % len(shape)
            y = w.add("MVN", "opset6", dict(normalize_variance="true", eps=a.get("epsilon", 1e-5), eps_mode="inside_sqrt"),
                      [value(ins[0]), i64(range(axis, len(shape)))], [(shape, etype, None)])[0]
            last = node.output[0]
            for kind, n in (("Multiply", ins[1]), ("Add", ins[2] if len(ins) > 2 else "")):
                if n:
                    y = w.add(kind, "opset1", dict(auto_broadcast="numpy"), [y, value(n)], [(shape, etype, None)])[0]
            w.layers[y.layer]["outputs"] = [(q, t, e, last) for q, t, e, _ in w.layers[y.layer]["outputs"]]
            w.layers[y.layer]["name"] = last
            vals[last] = y
        elif op == "Softmax":
            emit(node, "SoftMax", "opset8", dict(axis=a.get("axis", -1 if opset >= 13 else 1)), [value(ins[0])])
        elif op == "Transpose":
            perm = a.get("perm", list(reversed(range(len(shapes[ins[0]][0])))))
            emit(node, "Transpose", "opset1", {}, [value(ins[0]), i64(perm)])
        elif op == "Reshape":
            emit(node, "Reshape", "opset1", dict(special_zero="false" if a.get("allowzero", 0) else "true"),
                 [value(ins[0]), i64(consts[ins[1]])])
        elif op in ("Unsqueeze", "Squeeze"):
            axes = a["axes"] if "axes" in a else (consts[ins[1]] if len(ins) > 1 and ins[1] else None)
            data_in = [value(ins[0])] + ([i64(axes)] if axes is not None else [])
            emit(node, op, "opset1", {}, data_in)
        elif op == "Concat":
            emit(node, "Concat", "opset1", dict(axis=a["axis"]), [value(n) for n in ins])
        elif op == "Gather":
            emit(node, "Gather", "opset8", dict(batch_dims=0), [value(ins[0]), value(ins[1]),
                                                               const(np.int64(a.get("axis", 0)))])
        elif op == "Slice":
            starts, ends = consts[ins[1]], consts[ins[2]]
            axes = consts[ins[3]] if len(ins) > 3 and ins[3] else np.arange(len(starts))
            steps = consts[ins[4]] if len(ins) > 4 and ins[4] else np.ones(len(starts), np.int64)
            emit(node, "Slice", "opset8", {}, [value(ins[0]), i64(starts), i64(ends), i64(steps), i64(axes)])
        elif op == "TopK":
            emit(node, "TopK", "opset3", dict(axis=a.get("axis", -1), mode="max" if a.get("largest", 1) else "min",
                                              sort="value", index_element_type=TYPES[shapes[node.output[1]][1]][0]),
                 [value(ins[0]), const(np.int64(consts[ins[1]].reshape(-1)[0]))], 2)
        elif op == "Split":
            axis = a.get("axis", 0)
            split = a.get("split") if "split" in a else (consts[ins[1]].tolist() if len(ins) > 1 and ins[1] else None)
            n = len(node.output)
            if split is None:
                emit(node, "Split", "opset1", dict(num_splits=n), [value(ins[0]), const(np.int64(axis))], n)
            else:
                emit(node, "VariadicSplit", "opset1", {}, [value(ins[0]), const(np.int64(axis)), i64(split)], n)
        elif op == "DequantizeLinear":
            dequantize(node, a, ins)
        elif op == "QuantizeLinear":
            quantize(node, a, ins)
        elif op == "Conv":
            conv(node, a, ins)
        elif op == "Clip":
            lo = float(consts[ins[1]]) if len(ins) > 1 and ins[1] else float(a.get("min", -3.4e38))
            hi = float(consts[ins[2]]) if len(ins) > 2 and ins[2] else float(a.get("max", 3.4e38))
            emit(node, "Clamp", "opset1", dict(min=lo, max=hi), [value(ins[0])])
        elif op in UNARY4:
            emit(node, UNARY4[op], "opset4", {}, [value(ins[0])])
        elif op in UNARY3:
            emit(node, UNARY3[op], "opset4", {}, [value(ins[0])])
        elif op == "Round":
            emit(node, "Round", "opset5", dict(mode="half_to_even"), [value(ins[0])])
        elif op == "Mod":
            emit(node, "Mod" if a.get("fmod", 0) else "FloorMod", "opset1", dict(auto_broadcast="numpy"),
                 [value(n) for n in ins])
        elif op == "CumSum":
            emit(node, "CumSum", "opset3", dict(exclusive=flag(a, "exclusive"), reverse=flag(a, "reverse")),
                 [value(ins[0]), const(np.int64(consts[ins[1]].reshape(-1)[0]))])
        elif op == "GatherElements":
            emit(node, "GatherElements", "opset6", dict(axis=a.get("axis", 0)), [value(n) for n in ins])
        elif op == "GatherND":
            emit(node, "GatherND", "opset8", dict(batch_dims=a.get("batch_dims", 0)), [value(n) for n in ins])
        elif op == "ScatterND" and a.get("reduction", b"none") == b"none":
            emit(node, "ScatterNDUpdate", "opset4", {}, [value(n) for n in ins])
        elif op == "ScatterElements":
            how = {b"none": "none", b"add": "sum", b"mul": "prod", b"max": "max", b"min": "min"}[a.get("reduction", b"none")]
            emit(node, "ScatterElementsUpdate", "opset12", dict(reduction=how, use_init_val="true"),
                 [value(n) for n in ins] + [const(np.int64(a.get("axis", 0)))])
        elif op == "Tile":
            emit(node, "Tile", "opset1", {}, [value(ins[0]), i64(consts[ins[1]])])
        elif op in ("ArgMax", "ArgMin"):
            if a.get("select_last_index", 0):
                raise NotImplementedError("%s of the last of equals" % op)
            (shape, etype), (oshape, _) = shapes[ins[0]], shapes[node.output[0]]
            axis = a.get("axis", 0) % len(shape)
            one = [1 if k == axis else d for k, d in enumerate(shape)]
            top = w.add("TopK", "opset3", dict(axis=axis, mode="max" if op == "ArgMax" else "min", sort="value",
                                               index_element_type="i64"),
                        [value(ins[0]), const(np.int64(1))], [(one, etype, None), (one, 7, None)])[1]
            emit(node, "Reshape", "opset1", dict(special_zero="false"), [top, i64(oshape)])
        elif op == "OneHot":
            off, on = consts[ins[2]]
            emit(node, "OneHot", "opset1", dict(axis=a.get("axis", -1)),
                 [value(ins[0]), const(np.int64(consts[ins[1]].reshape(-1)[0])), const(on), const(off)])
        elif op == "LRN":
            # the squares of values above 256 overflow in fp16 (GoogLeNet's first maps reach thousands): alpha goes into them
            (shape, etype), one = shapes[ins[0]], dict(auto_broadcast="numpy")
            by = (a.get("alpha", 1e-4) / a["size"]) ** 0.5
            y = w.add("Multiply", "opset1", one, [value(ins[0]), const(TYPES[etype][2](by))], [(shape, etype, None)])[0]
            y = w.add("LRN", "opset1", dict(alpha=float(a["size"]), beta=a.get("beta", 0.75), bias=a.get("bias", 1.0),
                                            size=a["size"]), [y, i64([1])], [(shape, etype, None)])[0]
            emit(node, "Multiply", "opset1", one, [y, const(TYPES[etype][2](1 / by))])
        elif op == "InstanceNormalization":
            shape, etype = shapes[ins[0]]
            y = w.add("MVN", "opset6", dict(normalize_variance="true", eps=a.get("epsilon", 1e-5), eps_mode="inside_sqrt"),
                      [value(ins[0]), i64(range(2, len(shape)))], [(shape, etype, None)])[0]
            along = [1, -1] + [1] * (len(shape) - 2)
            y = w.add("Multiply", "opset1", dict(auto_broadcast="numpy"), [y, const(constant(ins[1]).reshape(along))],
                      [(shape, etype, None)])[0]
            emit(node, "Add", "opset1", dict(auto_broadcast="numpy"), [y, const(constant(ins[2]).reshape(along))])
        elif op == "GridSample":
            mode = {"linear": "bilinear", "cubic": "bicubic"}.get(a.get("mode", b"bilinear").decode(),
                                                                a.get("mode", b"bilinear").decode())
            emit(node, "GridSample", "opset9", dict(align_corners=flag(a, "align_corners"), mode=mode,
                                                    padding_mode=a.get("padding_mode", b"zeros").decode()),
                 [value(n) for n in ins])
        elif op in ("IsNaN", "IsInf"):
            emit(node, op, "opset10", dict(detect_negative="true", detect_positive="true") if op == "IsInf" else {},
                 [value(ins[0])])
        elif op == "RoiAlign":
            emit(node, "ROIAlign", "opset9", dict(
                pooled_h=a.get("output_height", 1), pooled_w=a.get("output_width", 1),
                sampling_ratio=a.get("sampling_ratio", 0), spatial_scale=a.get("spatial_scale", 1.0),
                mode=a.get("mode", b"avg").decode(), aligned_mode="half_pixel_for_nn" if opset >= 16 and a.get(
                    "coordinate_transformation_mode", b"half_pixel") == b"half_pixel" else "asymmetric"),
                 [value(n) for n in ins])
        elif op in ("LSTM", "GRU"):
            recurrent(node, a, ins)
        elif op == "HardSigmoid":
            etype = TYPES[shapes[ins[0]][1]][2]
            emit(node, "HardSigmoid", "opset1", {}, [value(ins[0]), const(etype(a.get("alpha", 0.2))),
                                                    const(etype(a.get("beta", 0.5)))])
        elif op == "Elu":
            emit(node, "Elu", "opset1", dict(alpha=a.get("alpha", 1.0)), [value(ins[0])])
        elif op in ("LeakyRelu", "PRelu"):
            shape, etype = shapes[ins[0]]
            slope = constant(ins[1]) if op == "PRelu" else np.asarray(a.get("alpha", 0.01), TYPES[etype][2])
            full = (1,) * (len(shape) - slope.ndim) + slope.shape
            if slope.size > 1 and (len(shape) < 2 or full[1] != slope.size):
                raise NotImplementedError("PRelu with slopes of shape %s" % (slope.shape,))
            slope = const(slope.reshape(-1))  # the IR's takes one slope, or one a channel
            emit(node, "PRelu", "opset1", {}, [value(ins[0]), slope])
        elif op == "Flatten":
            shape = shapes[node.output[0]][0]
            emit(node, "Reshape", "opset1", dict(special_zero="false"), [value(ins[0]), i64(shape)])
        elif op == "Expand":
            emit(node, "Broadcast", "opset3", dict(mode="bidirectional"), [value(ins[0]), i64(consts[ins[1]])])
        elif op in ("GlobalAveragePool", "GlobalMaxPool"):
            emit(node, "ReduceMean" if op == "GlobalAveragePool" else "ReduceMax", "opset1", dict(keep_dims="true"),
                 [value(ins[0]), i64(range(2, len(shapes[ins[0]][0])))])
        elif op in ("MaxPool", "AveragePool"):
            pool(node, a, ins)
        elif op == "BatchNormalization":
            if a.get("training_mode", 0) or len([n for n in node.output if n]) > 1:
                raise NotImplementedError("BatchNormalization in training mode")
            scale, bias, mean, var = (constant(n).astype(np.float64) for n in ins[1:5])
            shape, etype = shapes[ins[0]]
            k = scale / np.sqrt(var + a.get("epsilon", 1e-5))
            along = [1, -1] + [1] * (len(shape) - 2)
            mul, add = (const(v.astype(TYPES[etype][2]).reshape(along)) for v in (k, bias - mean * k))
            y = w.add("Multiply", "opset1", dict(auto_broadcast="numpy"), [value(ins[0]), mul], [(shape, etype, None)])[0]
            emit(node, "Add", "opset1", dict(auto_broadcast="numpy"), [y, add], extra_outs=[out(node)])
        elif op == "Gemm":
            gemm(node, a, ins)
        elif op == "Pad":
            mode = a.get("mode", b"constant").decode()
            pads = consts[ins[1]].tolist() if len(ins) > 1 else a["pads"]
            rank = len(shapes[ins[0]][0])
            axes = [int(x) % rank for x in consts[ins[3]]] if len(ins) > 3 and ins[3] else list(range(rank))
            begin, end = [0] * rank, [0] * rank
            for x, lo, hi in zip(axes, pads, pads[len(axes):]):
                begin[x], end[x] = lo, hi
            etype = TYPES[shapes[ins[0]][1]][2]
            fill = consts[ins[2]].reshape(()) if len(ins) > 2 and ins[2] else etype(a.get("value", 0))
            emit(node, "Pad", "opset1", dict(pad_mode=mode), [value(ins[0]), i64(begin), i64(end), const(fill)])
        elif op == "DepthToSpace" or op == "SpaceToDepth":
            mode = a.get("mode", b"DCR").decode()
            mode = {"DCR": "blocks_first", "CRD": "depth_first"}[mode] if op == "DepthToSpace" else "blocks_first"
            emit(node, op, "opset1", dict(mode=mode, block_size=a["blocksize"]), [value(ins[0])])
        elif op == "Resize":
            resize(node, a, ins)
        elif op == "ConvTranspose":
            deconv(node, a, ins)
        else:
            why = ": the data decides %s, and the NPU needs it fixed" % lower.UNFIXED[op] if op in lower.UNFIXED else ""
            raise NotImplementedError("ONNX %s is not written to OpenVINO IR here%s" % (op, why))

    io_in = [(i.name, ip or shapes[i.name][1], shapes[i.name][0]) for i in g.input if i.name not in init_names]
    io_out = []
    for o in g.output:
        name = aliases.get(o.name, o.name)
        v = vals[name]
        if op_ and op_ != v.etype:
            v = w.add("Convert", "opset1", dict(destination_type=TYPES[op_][0]), [v], [(v.shape, op_, None)])[0]
        # the producing port carries the output's name, and the layer is named after it (the driver reports outputs
        # by the producing layer's name; an Identity before the output would otherwise leave the inner name)
        layer = w.layers[v.layer]
        layer["outputs"] = [(p, s, t, o.name if p == v.port else nm) for p, s, t, nm in layer["outputs"]]
        if len(layer["outputs"]) == 1:
            layer["name"] = o.name
        w.add("Result", "opset1", {}, [v], [], o.name + "/sink_port_0", extra=' output_names="%s"' % esc(o.name))
        io_out.append((o.name, v.etype, v.shape))
    rt = {"is_new_api": "true", "use_indices_for_io_metadata": "true"}
    return w.xml(rt), b"".join(w.weights), (io_in, io_out)


def build_flags(io, platform="5020", turbo=False, extra=""):
    """The compile flags OpenVINO's NPU plugin passes the driver (arguments by index, legacy precision names)."""
    ins, outs = io

    def part(key, items, what):
        return '%s="%s"' % (key, " ".join("%d:%s" % (k, what(t, s)) for k, (_, t, s) in enumerate(items)))

    prec = lambda t, s: TYPES[t][1]  # noqa: E731
    lay = lambda t, s: LEGACY_LAYOUT.get(len(s), "BLOCKED")  # noqa: E731
    cfg = 'NPU_MAX_TILES="1" NPU_STEPPING="1" NPU_BATCH_MODE="COMPILER" NPU_PLATFORM="%s"' % platform
    if turbo:
        cfg += ' NPU_TURBO="YES"'
    return " ".join([part("--inputs_precisions", ins, prec), part("--inputs_layouts", ins, lay),
                     part("--outputs_precisions", outs, prec), part("--outputs_layouts", outs, lay),
                     "--config " + cfg + (" " + extra if extra else "")])
