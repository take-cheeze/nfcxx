#!/usr/bin/env python3
"""ONNX graph legalization for Metis/Voyager AIPU constraints, usable standalone or via onnxsim.simplify(..., custom_rewriter=...).

Ports explicit_auto_pad, gemm_transA_to_transpose, and maxpool_rowmajor_when_indices_unused from
onnx-simplifier/scripts/axelera/legalize.py to run against nfcxx's onnx/onnxsim dependency.
"""
from __future__ import annotations

import argparse
import collections

import onnx
import onnx.shape_inference
from onnx import helper


def _attr(node, name):
    for a in node.attribute:
        if a.name == name:
            return a
    return None


def _attr_int(node, name, default):
    a = _attr(node, name)
    return a.i if a is not None else default


def _attr_ints(node, name, default=None):
    a = _attr(node, name)
    return list(a.ints) if a is not None else default


def _attr_str(node, name, default):
    a = _attr(node, name)
    return a.s.decode("utf-8") if a is not None else default


def _set_attr(node, name, value):
    existing = _attr(node, name)
    if existing is not None:
        node.attribute.remove(existing)
    node.attribute.append(helper.make_attribute(name, value))


def _unique_name(model, stem):
    taken = (
        {i.name for i in model.graph.initializer}
        | {n.name for n in model.graph.node if n.name}
        | {o for n in model.graph.node for o in n.output}
    )
    name, k = stem, 0
    while name in taken:
        k += 1
        name = f"{stem}_{k}"
    return name


def _value_shapes(model):
    inferred = model
    try:
        inferred = onnx.shape_inference.infer_shapes(model, strict_mode=False)
    except Exception:
        pass
    shapes = {}
    for value in list(inferred.graph.input) + list(inferred.graph.value_info) + list(inferred.graph.output):
        dims = value.type.tensor_type.shape.dim
        if all(d.HasField("dim_value") for d in dims):
            shapes[value.name] = [d.dim_value for d in dims]
    for init in model.graph.initializer:
        shapes[init.name] = list(init.dims)
    return shapes


def _same_pads(auto_pad, spatial_in, kernel, strides, dilations):
    nd = len(kernel)
    if auto_pad == "VALID":
        return [0] * nd, [0] * nd
    begin, end = [0] * nd, [0] * nd
    for i in range(nd):
        out = -(-spatial_in[i] // strides[i])
        needed = max(0, (out - 1) * strides[i] + ((kernel[i] - 1) * dilations[i] + 1) - spatial_in[i])
        if auto_pad == "SAME_UPPER":
            begin[i] = needed // 2
            end[i] = needed - begin[i]
        else:
            end[i] = needed // 2
            begin[i] = needed - end[i]
    return begin, end


def explicit_auto_pad(model):
    shapes = _value_shapes(model)
    changed = 0
    for node in model.graph.node:
        if node.op_type not in ("Conv", "AveragePool", "MaxPool"):
            continue
        auto_pad = _attr_str(node, "auto_pad", "NOTSET")
        if auto_pad == "NOTSET":
            continue
        kernel = _attr_ints(node, "kernel_shape")
        if kernel is None and node.op_type == "Conv" and len(node.input) > 1:
            wshape = shapes.get(node.input[1])
            kernel = wshape[2:] if wshape else None
        xshape = shapes.get(node.input[0])
        if kernel is None or xshape is None or len(xshape) != len(kernel) + 2:
            continue
        nd = len(kernel)
        strides = _attr_ints(node, "strides", [1] * nd)
        dilations = _attr_ints(node, "dilations", [1] * nd)
        begin, end = _same_pads(auto_pad, xshape[2:], kernel, strides, dilations)
        _set_attr(node, "auto_pad", "NOTSET")
        _set_attr(node, "pads", begin + end)
        changed += 1
    return changed


def gemm_transA_to_transpose(model):
    out, changed = [], 0
    for node in model.graph.node:
        if node.op_type != "Gemm" or _attr_int(node, "transA", 0) == 0:
            out.append(node)
            continue
        stem = node.name or node.output[0]
        transposed = _unique_name(model, f"{stem}_A_T")
        out.append(
            helper.make_node(
                "Transpose",
                [node.input[0]],
                [transposed],
                perm=[1, 0],
                name=_unique_name(model, f"{stem}_transA"),
            )
        )
        node.input[0] = transposed
        _set_attr(node, "transA", 0)
        out.append(node)
        changed += 1
    if changed:
        del model.graph.node[:]
        model.graph.node.extend(out)
    return changed


def maxpool_rowmajor_when_indices_unused(model):
    changed = 0
    for node in model.graph.node:
        if node.op_type != "MaxPool" or _attr_int(node, "storage_order", 0) == 0:
            continue
        if len(node.output) > 1 and node.output[1]:
            continue
        _set_attr(node, "storage_order", 0)
        changed += 1
    return changed


RULES = {
    "explicit_auto_pad": explicit_auto_pad,
    "gemm_transA_to_transpose": gemm_transA_to_transpose,
    "maxpool_rowmajor_when_indices_unused": maxpool_rowmajor_when_indices_unused,
}


def legalize(model, rules=None):
    applied = collections.OrderedDict()
    for name in rules or RULES:
        applied[name] = RULES[name](model)
    return applied


def as_custom_rewriter(rules=None):
    def rewriter(model):
        applied = legalize(model, rules)
        return None if any(applied.values()) else False

    return rewriter


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--rules", nargs="*", choices=sorted(RULES))
    parser.add_argument("--simplify", action="store_true", help="Run onnxsim.simplify with custom_rewriter")
    args = parser.parse_args(argv)

    model = onnx.load(args.input)
    if args.simplify:
        import onnxsim

        model, ok = onnxsim.simplify(model, custom_rewriter=as_custom_rewriter(args.rules))
        if not ok:
            raise RuntimeError("onnxsim.simplify validation failed")
    else:
        for name, n in legalize(model, args.rules).items():
            print(f"  {name}: {n} sites")
    onnx.save(model, args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
