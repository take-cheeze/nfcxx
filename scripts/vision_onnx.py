#!/usr/bin/env python3
"""ffmpeg and OpenCV filters in ONNX models, by the proved compiler in lean/Vision.

    vision_onnx.py -o OUT.onnx "1080 1920" hflip "cv.gaussian 5" negate     one graph of standard operators, fused
    vision_onnx.py --custom -o OUT.onnx "1080 1920" hflip ...               a node of a custom domain for each filter
    vision_onnx.py --lower IN.onnx -o OUT.onnx                              IN's custom nodes to standard ones, fused
    vision_onnx.py --define IN.onnx -o OUT.onnx                             give IN's custom nodes their definitions
    vision_onnx.py --ops                                                    the custom operators

A custom node has its definition in the model, as a function of standard operators: what the compiler answers for that
filter and image size. So a runtime needs no kernel for it, and may have one (tools/vision-ops).

The filters are listed in lean/Vision/Text.lean. This file only puts the lines that vision_onnx answers into a protobuf.
The operators for colours and sizes (CvtColor, InRange, Resize; scale) read and write several planes. They are not proved:
scripts/vision_resize.py and scripts/vision_swscale.py write them, and tests compare them with OpenCV and ffmpeg.
Images are one plane of 8-bit pixels, [1, 1, H, W]. VISION_ONNX=PATH names the compiler (default: the lake build,
`cd lean && lake build vision_onnx`).
"""
import argparse
import os
import subprocess
import sys

import numpy as np
import onnx
from onnx import TensorProto, checker, helper, numpy_helper, shape_inference

import vision_filters
import vision_filters_counts
import vision_filters_scope
import vision_filters_geq
import vision_filters_key
import vision_filters_measure
import vision_filters_time
import vision_filters_xfade
import vision_filters_360
import vision_filters_denoise
import vision_filters_freq
import vision_filters_spatial
import vision_filters_warp
import vision_ints
import vision_resize
import vision_swscale

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TYPES = {"u8": np.uint8, "i8": np.int8, "i32": np.int32, "i64": np.int64}
CV, FF = "nfcxx.opencv", "nfcxx.ffmpeg"
DOMAINS = (CV, FF)
OPSET, IR = 18, 10  # IR 10 has the overloads of functions


# --- The custom operators: (domain, name) -> (attributes, node's attributes -> line of a request).

def _ints(v):
    return " ".join(str(int(i)) for i in v)


def _radius(n):
    if n < 1 or n % 2 == 0:
        raise ValueError(f"the size of a window is odd, not {n}")
    return n // 2


def _side(k):
    n = int(round(len(k) ** 0.5))
    if n * n != len(k):
        raise ValueError(f"{len(k)} weights are no square")
    return n


def _flip(a):
    if a["flipCode"] not in (0, 1):
        raise ValueError("flipCode is 0 or 1; -1 is both, one after the other")
    return ("vflip", "hflip")[a["flipCode"]]


def _convolution(a):
    k = a["matrix"]
    rdiv, bias = np.float32(a["rdiv"]), float(a["bias"])
    if not (np.isfinite(rdiv) and rdiv > 0):
        raise ValueError("rdiv is positive: what ffmpeg uses, 1 / sum when it is not given")
    num, den = float(rdiv).as_integer_ratio()
    b_num, b_den = bias.as_integer_ratio()
    both = max(den, b_den)  # powers of two
    return (f"ff.convolution {a['border']} {_radius(_side(k))} {num * (both // den)} {both.bit_length() - 1} "
            f"{b_num * (both // b_den)} {_ints(k)}")


OPS = {
    (CV, "BitwiseNot"): ((), lambda a: "negate"),
    (CV, "LUT"): (("table",), lambda a: "table " + _ints(a["table"])),
    (CV, "Threshold"): (("thresh", "maxval", "type"), lambda a: f"threshold {a['type']} {a['thresh']} {a['maxval']}"),
    (CV, "Flip"): (("flipCode",), _flip),
    (CV, "Transpose"): ((), lambda a: "transpose"),
    (CV, "CopyMakeBorder"): (("top", "bottom", "left", "right", "borderType"),
                             lambda a: f"border {a['borderType']} {a['top']} {a['bottom']} {a['left']} {a['right']}"),
    (CV, "GaussianBlur"): (("ksize",), lambda a: f"cv.gaussian {a['ksize']}"),
    (CV, "Blur"): (("ksize",), lambda a: f"cv.blur {_radius(a['ksize'])}"),
    (CV, "Filter2D"): (("kernel", "divisor"),
                       lambda a: f"cv.filter2d {_radius(_side(a['kernel']))} {a['divisor']} {_ints(a['kernel'])}"),
    (CV, "Erode"): (("ksize",), lambda a: f"cv.erode {_radius(a['ksize'])}"),
    (CV, "Dilate"): (("ksize",), lambda a: f"cv.dilate {_radius(a['ksize'])}"),
    (FF, "negate"): ((), lambda a: "negate"),
    (FF, "lut"): (("table",), lambda a: "table " + _ints(a["table"])),
    (FF, "hflip"): ((), lambda a: "hflip"),
    (FF, "vflip"): ((), lambda a: "vflip"),
    (FF, "transpose"): ((), lambda a: "transpose"),
    (FF, "crop"): (("x", "y", "w", "h"), lambda a: f"crop {a['y']} {a['x']} {a['h']} {a['w']}"),
    (FF, "convolution"): (("matrix", "rdiv", "bias", "border"), _convolution),
    (FF, "erosion"): ((), lambda a: "ff.erosion"),
    (FF, "dilation"): ((), lambda a: "ff.dilation"),
}


# Those that are written in scripts, on planes: (domain, name) -> (attributes, f(Ints, planes, attributes) -> planes)
WRITTEN = {(d, n): v for d, m in ((CV, vision_resize), *((FF, m) for m in (vision_swscale, vision_filters, vision_filters_time, vision_filters_key, vision_filters_warp, vision_filters_geq,
                                                              vision_filters_denoise, vision_filters_spatial, vision_filters_360,
                                                              vision_filters_counts, vision_filters_scope, vision_filters_measure,
                                                              vision_filters_xfade, vision_filters_freq))) for n, v in m.WRITTEN.items()}


def custom_node(domain, name, inp, out, **attrs):
    """A node of the operator; its attributes are all given, as in `--ops`. inp, out: a name, or the names of the planes."""
    want = (WRITTEN if (domain, name) in WRITTEN else OPS)[domain, name][0]
    if set(attrs) != set(want):
        raise ValueError(f"{domain}::{name} has the attributes {', '.join(want) or 'none'}")
    node = helper.make_node(name, *([v] if isinstance(v, str) else list(v) for v in (inp, out)), domain=domain, **{k: v for k, v in attrs.items() if v != []})
    node.attribute.extend(helper.make_attribute(k, v, attr_type=onnx.AttributeProto.INTS) for k, v in attrs.items() if v == [])
    return node


def attributes(node):
    attrs = {a.name: helper.get_attribute_value(a) for a in node.attribute}
    return {k: v.decode() if isinstance(v, bytes) else v for k, v in attrs.items()}


def is_written(node):
    return (node.domain, node.op_type) in WRITTEN


def write(node, sizes, prefix="", names=None):
    """(sizes of the results, nodes, initializers) of a node of WRITTEN for inputs of these sizes. names: (inputs, outputs)"""
    ins, outs = names or (list(node.input), list(node.output))
    want, f = WRITTEN[node.domain, node.op_type]
    attrs = attributes(node)
    if set(attrs) != set(want):
        raise ValueError(f"{node.domain}::{node.op_type} has the attributes {', '.join(want)}")
    g = vision_ints.Ints(prefix)
    try:
        got = f(g, [g.image(n, s) for n, s in zip(ins, sizes)], attrs)
    except OverflowError as e:
        raise ValueError(f"{node.op_type}: these weights leave 32 bits ({e})") from None
    if len(got) != len(outs):
        raise ValueError(f"{node.domain}::{node.op_type} has {len(got)} outputs here, not {len(outs)}")
    return [v.size for v in got], *g.finish(got, outs)


def filter_of(node):
    """The line of a request that a custom node stands for."""
    if (node.domain, node.op_type) not in OPS:
        raise ValueError(f"no operator {node.domain}::{node.op_type}")
    want, line = OPS[node.domain, node.op_type]
    attrs = attributes(node)
    if set(attrs) != set(want) or len(node.input) != 1 or len(node.output) != 1:
        raise ValueError(f"{node.domain}::{node.op_type} has one input, one output and the attributes "
                         f"{', '.join(want) or 'none'}")
    return line(attrs)


def node_of(line, inp, out):
    """The custom node for the line of a request."""
    name, *args = line.split()
    kind = args.pop(0) if name in ("threshold", "border", "ff.convolution") and args else None
    n = [int(a) for a in args]
    if name == "table":
        return custom_node(CV, "LUT", inp, out, table=n)
    if name == "threshold":
        return custom_node(CV, "Threshold", inp, out, type=kind, thresh=n[0], maxval=n[1])
    if name == "border":
        return custom_node(CV, "CopyMakeBorder", inp, out, borderType=kind, top=n[0], bottom=n[1], left=n[2], right=n[3])
    if name in ("cv.gaussian", "cv.blur", "cv.erode", "cv.dilate"):
        op = {"cv.gaussian": "GaussianBlur", "cv.blur": "Blur", "cv.erode": "Erode", "cv.dilate": "Dilate"}[name]
        return custom_node(CV, op, inp, out, ksize=n[0] if op == "GaussianBlur" else 2 * n[0] + 1)
    if name == "cv.filter2d":
        return custom_node(CV, "Filter2D", inp, out, divisor=n[1], kernel=n[2:])
    if name == "crop":
        return custom_node(FF, "crop", inp, out, y=n[0], x=n[1], h=n[2], w=n[3])
    if name == "ff.convolution":
        return custom_node(FF, "convolution", inp, out, border=kind, rdiv=float(np.ldexp(float(n[1]), -n[2])),
                           bias=float(np.ldexp(float(n[3]), -n[2])), matrix=n[4:])
    if name in ("negate", "hflip", "vflip", "transpose", "ff.erosion", "ff.dilation"):
        return custom_node(FF, name.removeprefix("ff."), inp, out)
    raise ValueError(f"not a filter: {line[:60]}")


# --- The compiler's answers as ONNX.

def compile_text(size, filters):
    """The answer of the compiler, or ValueError with its reason."""
    exe = os.environ.get("VISION_ONNX") or os.path.join(ROOT, "lean/.lake/build/bin/vision_onnx")
    got = subprocess.run([exe, "%d %d" % tuple(size), *filters], capture_output=True, text=True)
    if not got.stdout.startswith("ok"):
        raise ValueError((got.stdout or got.stderr).strip())
    return got.stdout


def parts(text, inp, out, prefix=""):
    """(size of the result, nodes, initializers) from the value `inp` to `out`; every other name starts with `prefix`."""
    lines = text.splitlines()
    out_size = [int(v) for v in lines[0].split()[1:]]
    nodes, inits, last = [], [], "v0"
    for line in lines[1:]:
        kind, rest = line.split(" ", 1)
        if kind == "i":
            name, dtype, dims, *vals = rest.split()
            shape = [] if dims == "-" else [int(d) for d in dims.split(",")]
            if dtype == "f32":
                value = np.float32(np.ldexp(float(vals[0]), -int(vals[1])))
            else:
                value = np.array([int(v) for v in vals], dtype=TYPES[dtype]).reshape(shape)
            inits.append(numpy_helper.from_array(np.asarray(value), name))
        else:
            left, right = rest.split(";")
            op, last, *ins = left.split()
            attrs = {}
            for a in right.split():
                key, vals = a.split("=")
                vals = [int(v) for v in vals.split(",")]
                attrs[key] = vals if len(vals) > 1 else vals[0]
            nodes.append(helper.make_node(op, ins, [last], **attrs))
    if not nodes:
        nodes, last = [helper.make_node("Identity", ["v0"], ["v1"])], "v1"
    names = {"v0": inp, last: out}
    for n in nodes:
        n.input[:] = [names.get(i, prefix + i) for i in n.input]
        n.output[:] = [names.get(o, prefix + o) for o in n.output]
    for t in inits:
        t.name = prefix + t.name
    return out_size, nodes, inits


def imports():
    """What a model imports whose custom nodes are not defined yet."""
    return [helper.make_opsetid("", OPSET), *(helper.make_opsetid(d, 1) for d in DOMAINS)]


def image(name, size):
    return helper.make_tensor_value_info(name, TensorProto.UINT8, [1, 1, *size])


def build(size, filters):
    """The filters fused into one graph of standard operators."""
    out_size, nodes, inits = parts(compile_text(size, filters), "x", "y")
    graph = helper.make_graph(nodes, "vision", [image("x", size)], [image("y", out_size)], inits)
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", OPSET)], ir_version=8)
    checker.check_model(model, full_check=True)
    return model


def build_custom(size, filters):
    """A custom node for each filter, with the definitions."""
    names = ["x", *(f"t{i}" for i in range(1, len(filters))), "y"]
    nodes = [node_of(f, names[i], names[i + 1]) for i, f in enumerate(filters)]
    if not nodes:
        raise ValueError("no filters")
    # the size of the result comes from `define`, which knows it
    graph = helper.make_graph(nodes, "vision", [image("x", size)], [helper.make_tensor_value_info("y", TensorProto.UINT8, None)])
    return define(helper.make_model(graph, opset_imports=imports(), ir_version=IR))


# --- Custom nodes in a model.

class Sizes:
    """The shapes of a model's values, as far as they are known."""

    def __init__(self, model):
        self.model = model
        self.known = {}
        self.read(model)

    def read(self, model):
        g = model.graph
        for v in [*g.input, *g.value_info, *g.output]:
            t = v.type.tensor_type
            if t.HasField("shape") and all(d.HasField("dim_value") for d in t.shape.dim):
                self.known.setdefault(v.name, (t.elem_type, [d.dim_value for d in t.shape.dim]))

    def image(self, name):
        if name not in self.known:  # behind standard operators that follow a custom one
            m = onnx.ModelProto()
            m.CopyFrom(self.model)
            have = {v.name for v in [*m.graph.input, *m.graph.output, *m.graph.value_info]}
            for k, (elem, shape) in self.known.items():
                if k not in have:
                    m.graph.value_info.append(helper.make_tensor_value_info(k, elem, shape))
            self.read(shape_inference.infer_shapes(m))
        elem, shape = self.known.get(name, (None, None))
        if elem != TensorProto.UINT8 or len(shape) != 4 or shape[:2] != [1, 1]:
            raise ValueError(f"the input {name} of a filter must be known to be uint8 of shape [1, 1, H, W], with H and W fixed")
        return shape[2:]

    def set(self, name, size):
        self.known[name] = (TensorProto.UINT8, [1, 1, *size])

    def fill(self, model):
        """Shapes for the outputs that have none."""
        for v in model.graph.output:
            if v.name in self.known and not v.type.tensor_type.HasField("shape"):
                elem, shape = self.known[v.name]
                v.CopyFrom(helper.make_tensor_value_info(v.name, elem, shape))


def _import_domains(model):
    """Leaves the imports of the domains that are used."""
    used = {n.domain for n in model.graph.node} | {f.domain for f in model.functions}
    keep = [o for o in model.opset_import if o.domain not in DOMAINS]
    keep += [helper.make_opsetid(d, 1) for d in DOMAINS if d in used]
    del model.opset_import[:]
    model.opset_import.extend(keep)
    for o in model.opset_import:
        if o.domain in ("", "ai.onnx") and o.version < OPSET:
            raise ValueError(f"the model has opset {o.version}; the filters need {OPSET} (onnx.version_converter)")


def _ours(model):
    """The model's custom nodes; those inside the body of an If or a Loop are refused, not passed by."""
    def inner(graph):
        for n in graph.node:
            if n.domain in DOMAINS:
                raise ValueError(f"{n.domain}::{n.op_type} in a subgraph is not supported")
            for a in n.attribute:
                for g in [a.g, *a.graphs]:
                    inner(g)
    for n in model.graph.node:
        for a in n.attribute:
            for g in [a.g, *a.graphs]:
                inner(g)


def define(model):
    """A copy in which every custom node has its definition, for the size of its input, as a function of the model."""
    _ours(model)
    out = onnx.ModelProto()
    out.CopyFrom(model)
    out.ir_version = max(out.ir_version, IR)
    kept = [f for f in out.functions if f.domain not in DOMAINS]
    del out.functions[:]
    out.functions.extend(kept)
    sizes, done = Sizes(out), {}
    for node in out.graph.node:
        if node.domain not in DOMAINS:
            continue
        size = sizes.image(node.input[0])
        if is_written(node):
            _define_written(out, node, sizes, done)
            continue
        line = filter_of(node)
        key = (node.domain, node.op_type, line, tuple(size))
        if key not in done:
            overload = f"{size[0]}x{size[1]}_{len(done)}"
            out_size, nodes, inits = parts(compile_text(size, [line]), "x", "y")
            body = [helper.make_node("Constant", [], [t.name], value=t) for t in inits] + nodes
            f = helper.make_function(node.domain, node.op_type, ["x"], ["y"], body, [helper.make_opsetid("", OPSET)],
                                     attributes=list(OPS[node.domain, node.op_type][0]), overload=overload,
                                     doc_string=line if len(line) < 200 else line[:200] + "...")
            out.functions.append(f)
            done[key] = overload, out_size
        node.overload, out_size = done[key]
        sizes.set(node.output[0], out_size)
    sizes.fill(out)
    _import_domains(out)
    checker.check_model(out)
    return out


def _define_written(out, node, sizes, done):
    each = [sizes.image(i) for i in node.input]
    key = (node.domain, node.op_type, repr(sorted(attributes(node).items())), repr(each), len(node.output))
    if key not in done:
        names = [f"x{i}" for i in range(len(node.input))], [f"y{i}" for i in range(len(node.output))]
        out_sizes, nodes, inits = write(node, each, names=names)
        body = [helper.make_node("Constant", [], [t.name], value=t) for t in inits] + nodes
        overload = f"{each[0][0]}x{each[0][1]}_{len(done)}"
        out.functions.append(helper.make_function(node.domain, node.op_type, *names, body, [helper.make_opsetid("", OPSET)],
                                                  attributes=list(WRITTEN[node.domain, node.op_type][0]), overload=overload))
        done[key] = overload, out_sizes
    node.overload, out_sizes = done[key]
    for name, size in zip(node.output, out_sizes):
        sizes.set(name, size)


def lower(model):
    """A copy without custom nodes. Filters in a row, with nothing else reading what is between them, are fused."""
    _ours(model)
    out = onnx.ModelProto()
    out.CopyFrom(model)
    kept = [f for f in out.functions if f.domain not in DOMAINS]
    del out.functions[:]
    out.functions.extend(kept)
    readers, inside = {}, {v.name for v in out.graph.output}
    for i, n in enumerate(out.graph.node):
        for name in n.input:
            readers.setdefault(name, []).append(i)
        for a in n.attribute:
            for g in [a.g, *a.graphs]:  # a subgraph may read any value by its name
                inside.update(name for m in g.node for name in m.input)
                inside.update(v.name for v in g.output)
    sizes, nodes, taken, count = Sizes(out), [], set(), 0
    for i, node in enumerate(out.graph.node):
        if i in taken:
            continue
        if node.domain not in DOMAINS:
            nodes.append(node)
            continue
        if is_written(node):
            size, new, inits = write(node, [sizes.image(i) for i in node.input], f"vision_{count}_{node.output[0]}_")
            count += 1
            nodes += new
            out.graph.initializer.extend(inits)
            for name, s in zip(node.output, size):
                sizes.set(name, s)
            continue
        chain = [node]
        while chain[-1].output[0] not in inside and len(readers.get(chain[-1].output[0], [])) == 1:
            j = readers[chain[-1].output[0]][0]
            if out.graph.node[j].domain not in DOMAINS or is_written(out.graph.node[j]):
                break
            taken.add(j)
            chain.append(out.graph.node[j])
        text = compile_text(sizes.image(node.input[0]), [filter_of(n) for n in chain])
        end = chain[-1].output[0]
        size, new, inits = parts(text, node.input[0], end, prefix=f"vision_{count}_{end}_")
        count += 1
        nodes += new
        out.graph.initializer.extend(inits)
        sizes.set(end, size)
    gone = {o for n in model.graph.node if n.domain in DOMAINS for o in n.output} - {o for n in nodes for o in n.output}
    values = [v for v in out.graph.value_info if v.name not in gone]
    nodes = [onnx.NodeProto.FromString(n.SerializeToString()) for n in nodes]
    del out.graph.node[:], out.graph.value_info[:]
    out.graph.node.extend(nodes)
    out.graph.value_info.extend(values)
    sizes.fill(out)
    _import_domains(out)
    checker.check_model(out, full_check=True)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", metavar="OUT.onnx")
    how = ap.add_mutually_exclusive_group()
    how.add_argument("--custom", action="store_true")
    how.add_argument("--lower", metavar="IN.onnx")
    how.add_argument("--define", metavar="IN.onnx")
    how.add_argument("--ops", action="store_true")
    ap.add_argument("size", nargs="?", help='"H W"')
    ap.add_argument("filter", nargs="*")
    a = ap.parse_args()
    if a.ops:
        for (domain, name), (attrs, _) in (OPS | WRITTEN).items():
            print(f"{domain}::{name}({', '.join(attrs)})")
        return
    if not a.o or bool(a.lower or a.define) == bool(a.size):
        ap.error("-o OUT.onnx, and either a model or a size with filters")
    try:
        if a.lower or a.define:
            model = (lower if a.lower else define)(onnx.load(a.lower or a.define))
        else:
            model = (build_custom if a.custom else build)([int(v) for v in a.size.split()], a.filter)
    except ValueError as e:
        sys.exit("vision_onnx: %s" % e)
    with open(a.o, "wb") as f:
        f.write(model.SerializeToString())


if __name__ == "__main__":
    main()
