#!/usr/bin/env python3
"""Writes ONNX models made with the onnx package (not by nfcuop) together with the inputs and what onnxruntime computes, for the
importer test tests/uop/test_onnx.cpp (hir::Graph::from_onnx): DIR/<name>.onnx and DIR/<name>.json (same layout as the models of
test_np.cpp: {"inputs": {name: array}, "outputs": {name: array}}).
usage: onnx_import_gen.py DIR"""
import json, os, sys

try:
    import numpy as np, onnx, onnxruntime as ort
    from onnx import TensorProto as TP, helper as h, numpy_helper as nh
except ImportError as e:
    print("SKIP onnx_import_gen: %s" % e)
    sys.exit(0)

out = sys.argv[1]
os.makedirs(out, exist_ok=True)
rng = np.random.RandomState(7)

def arr_json(a):
    names = {np.dtype("bool"): "bool", np.dtype("int8"): "int8", np.dtype("uint8"): "uint8", np.dtype("int32"): "int32", np.dtype("int64"): "int64", np.dtype("float32"): "float32", np.dtype("float64"): "float64"}
    return {"dtype": names[a.dtype], "shape": list(a.shape), "data": [None if (isinstance(x, float) and x != x) else (bool(x) if a.dtype == np.bool_ else x.item()) for x in a.reshape(-1)]}

def vi(name, dt, shape):
    return h.make_tensor_value_info(name, dt, shape)

def save(name, graph, opset, feeds, ir=8):
    m = h.make_model(graph, opset_imports=[h.make_opsetid("", opset)])
    m.ir_version = ir
    onnx.checker.check_model(m, full_check=True)
    path = os.path.join(out, name + ".onnx")
    onnx.save(m, path)
    sess = ort.InferenceSession(path, providers=["CPUExecutionProvider"])
    names = [o.name for o in sess.get_outputs()]
    got = sess.run(names, feeds)
    spec = {"inputs": {k: arr_json(v) for k, v in feeds.items()}, "outputs": {n: arr_json(g) for n, g in zip(names, got)}}
    json.dump(spec, open(os.path.join(out, name + ".json"), "w"))

f32 = np.float32
x = rng.uniform(-1, 1, (3, 4)).astype(f32)
w = rng.uniform(-1, 1, (4, 2)).astype(f32)

# 1. typed (not raw) initializer data, Constant nodes of every flavour, an initializer that is also a graph input (IR 3 style)
w_typed = h.make_tensor("w", TP.FLOAT, [4, 2], [float(v) for v in w.reshape(-1)])
ints_typed = h.make_tensor("shape", TP.INT64, [2], [3, 2])
g = h.make_graph(
    [
        h.make_node("MatMul", ["x", "w"], ["y"]),
        h.make_node("Constant", [], ["half"], value_float=0.5),
        h.make_node("Constant", [], ["bias"], value=nh.from_array(np.array([0.25, -0.5], dtype=f32), "b")),
        h.make_node("Constant", [], ["sh"], value_ints=[2, 3]),
        h.make_node("Constant", [], ["scal"], value=nh.from_array(np.array(2.0, dtype=f32), "s")),
        h.make_node("Add", ["y", "bias"], ["yb"]),
        h.make_node("Mul", ["yb", "half"], ["ym"]),
        h.make_node("Reshape", ["ym", "sh"], ["r"]),
        h.make_node("Mul", ["r", "scal"], ["z"]),
        h.make_node("Reshape", ["z", "shape"], ["z2"]),
    ],
    "typed", [vi("x", TP.FLOAT, [3, 4]), vi("w", TP.FLOAT, [4, 2])], [vi("z", TP.FLOAT, [2, 3]), vi("z2", TP.FLOAT, [3, 2])],
    initializer=[w_typed, ints_typed])
save("imp_typed", g, 17, {"x": x}, ir=4)

# 2. attributes: Cast to, Transpose perm, Softmax axis, Concat axis, Clip min/max inputs, ReduceMean with axes as an attribute (opset 17),
#    ReduceSum with axes as an input, Squeeze/Unsqueeze axes as inputs, Gemm-free; a Where on int64 and bool
g = h.make_graph(
    [
        h.make_node("Transpose", ["x"], ["xt"], perm=[1, 0]),
        h.make_node("Softmax", ["xt"], ["sm"], axis=0),
        h.make_node("Concat", ["sm", "xt"], ["cc"], axis=1),
        h.make_node("Clip", ["cc", "lo", "hi"], ["cl"]),
        h.make_node("ReduceMean", ["cl"], ["rm"], axes=[1], keepdims=1),
        h.make_node("ReduceSum", ["cl", "ax0"], ["rs"], keepdims=0),
        h.make_node("Unsqueeze", ["rs", "ax0"], ["us"]),
        h.make_node("Squeeze", ["us", "ax0"], ["sq"]),
        h.make_node("Cast", ["x"], ["xi"], to=TP.INT64),
        h.make_node("Greater", ["x", "zero"], ["gt"]),
        h.make_node("Where", ["gt", "x", "negx"], ["wh"]),
        h.make_node("Neg", ["x"], ["negx"]),
    ],
    "attrs", [vi("x", TP.FLOAT, [3, 4])], [vi("rm", TP.FLOAT, [4, 1]), vi("sq", TP.FLOAT, [6]), vi("xi", TP.INT64, [3, 4]), vi("wh", TP.FLOAT, [3, 4]), vi("gt", TP.BOOL, [3, 4])],
    initializer=[nh.from_array(np.array(-0.2, dtype=f32), "lo"), nh.from_array(np.array(0.3, dtype=f32), "hi"), nh.from_array(np.array([0], dtype=np.int64), "ax0"),
                 nh.from_array(np.array(0.0, dtype=f32), "zero")])
# nodes must be topologically sorted: move Neg before Where
nodes = list(g.node)
neg = nodes.pop(11)
nodes.insert(10, neg)
del g.node[:]
g.node.extend(nodes)
save("imp_attrs", g, 17, {"x": x})

# 3. float64 and int32 with broadcasting, Max/Min/Mod/Equal
d = rng.uniform(-3, 3, (2, 3)).astype(np.float64)
e = np.array([[1, 2, 3], [4, 5, 6]], dtype=np.int32)
g = h.make_graph(
    [
        h.make_node("Sin", ["d"], ["s"]),
        h.make_node("Max", ["s", "dd"], ["mx"]),
        h.make_node("Min", ["d", "dd"], ["mn"]),
        h.make_node("Mod", ["e", "three"], ["md"]),
        h.make_node("Equal", ["md", "one"], ["eq"]),
        h.make_node("Div", ["mx", "mn"], ["dv"]),
    ],
    "f64", [vi("d", TP.DOUBLE, [2, 3]), vi("e", TP.INT32, [2, 3])], [vi("dv", TP.DOUBLE, [2, 3]), vi("md", TP.INT32, [2, 3]), vi("eq", TP.BOOL, [2, 3])],
    initializer=[nh.from_array(np.array([0.5, -0.25, 1.0], dtype=np.float64), "dd"), nh.from_array(np.array(3, dtype=np.int32), "three"), nh.from_array(np.array(1, dtype=np.int32), "one")])
save("imp_f64", g, 18, {"d": d, "e": e})

# 4. a model through onnx's own shape inference and the onnx optimizer-free path: slices with steps, Pad, Expand
g = h.make_graph(
    [
        h.make_node("Slice", ["x", "st", "en", "axs", "stp"], ["sl"]),
        h.make_node("Pad", ["sl", "pads"], ["pd"]),
        h.make_node("Expand", ["pd", "shp"], ["ex"]),
        h.make_node("LogSoftmax", ["ex"], ["ls"], axis=-1),
        h.make_node("Abs", ["ls"], ["ab"]),
    ],
    "slices", [vi("x", TP.FLOAT, [3, 4])], [vi("ab", TP.FLOAT, [4, 2, 3])],
    initializer=[nh.from_array(np.array(a, dtype=np.int64), n) for n, a in
                 [("st", [0, 3]), ("en", [3, -5]), ("axs", [0, 1]), ("stp", [2, -2]), ("pads", [0, 1, 0, 0]), ("shp", [4, 2, 3])]])
save("imp_slices", g, 18, {"x": x})

# 5. the forward operators of hir (Conv with groups, MaxPool, AveragePool, the three normalizations, Gemm, Erf, Gather) as the onnx
#    package writes them (its own attribute encoding, opset 18), computed by onnxruntime
xc = rng.uniform(-1, 1, (2, 3, 6, 5)).astype(f32)
w4 = rng.uniform(-1, 1, (4, 3, 2, 2)).astype(f32)
w3 = rng.uniform(-1, 1, (3, 1, 2, 2)).astype(f32)
g = h.make_graph(
    [
        h.make_node("Conv", ["x", "w4", "b4"], ["c1"], strides=[1, 2], pads=[0, 1, 1, 0]),
        h.make_node("Conv", ["x", "w3"], ["c2"], group=3, strides=[1, 2], pads=[0, 1, 1, 0]),
    ],
    "conv", [vi("x", TP.FLOAT, [2, 3, 6, 5])], [vi("c1", TP.FLOAT, [2, 4, 6, 3]), vi("c2", TP.FLOAT, [2, 3, 6, 3])],
    initializer=[nh.from_array(w4, "w4"), nh.from_array(w3, "w3"), nh.from_array(np.array([0.5, -0.5, 0.25, 0.0], dtype=f32), "b4")])
save("imp_fwd_conv", g, 18, {"x": xc})

xp = rng.uniform(-2, 2, (2, 3, 4, 5)).astype(f32)
g = h.make_graph(
    [
        h.make_node("MaxPool", ["x"], ["mp"], kernel_shape=[2, 2], strides=[2, 2]),
        h.make_node("AveragePool", ["x"], ["ap"], kernel_shape=[3, 3], pads=[1, 1, 1, 1]),
        h.make_node("BatchNormalization", ["x", "s", "b", "mu", "va"], ["bn"], epsilon=0.001),
        h.make_node("InstanceNormalization", ["x", "s", "b"], ["inn"]),
        h.make_node("LayerNormalization", ["x", "ls", "lb"], ["lnn"], axis=-2),
        h.make_node("Gemm", ["a", "w2", "c2"], ["gm"], alpha=1.5, beta=0.5, transB=0),
        h.make_node("Erf", ["gm"], ["ef"]),
        h.make_node("Gather", ["ef", "gidx"], ["gat"], axis=0),
    ],
    "pool_norm", [vi("x", TP.FLOAT, [2, 3, 4, 5]), vi("a", TP.FLOAT, [3, 4])],
    [vi("mp", TP.FLOAT, [2, 3, 2, 2]), vi("ap", TP.FLOAT, [2, 3, 4, 5]), vi("bn", TP.FLOAT, [2, 3, 4, 5]), vi("inn", TP.FLOAT, [2, 3, 4, 5]),
     vi("lnn", TP.FLOAT, [2, 3, 4, 5]), vi("gat", TP.FLOAT, [2, 2])],
    initializer=[nh.from_array(np.array([0.5, 1.0, 1.5], dtype=f32), "s"), nh.from_array(np.array([0.1, -0.1, 0.0], dtype=f32), "b"),
                 nh.from_array(np.array([0.0, 0.2, -0.4], dtype=f32), "mu"), nh.from_array(np.array([1.0, 0.5, 2.0], dtype=f32), "va"),
                 nh.from_array(rng.uniform(0.5, 1.5, (4, 5)).astype(f32), "ls"), nh.from_array(rng.uniform(-0.5, 0.5, (4, 5)).astype(f32), "lb"),
                 nh.from_array(rng.uniform(-1, 1, (4, 2)).astype(f32), "w2"), nh.from_array(np.array([0.25, -0.5], dtype=f32), "c2"),
                 nh.from_array(np.array([1, 0], dtype=np.int64), "gidx")])
save("imp_fwd_pool_norm", g, 18, {"x": xp, "a": rng.uniform(-1, 1, (3, 4)).astype(f32)})

# 6. the int8 quantization operators as the onnx package writes them (opset 18): QuantizeLinear per tensor and per axis,
#    DequantizeLinear, MatMulInteger with zero points (and the Cast and Mul a dynamic quantizer puts after it), QLinearMatMul with B
#    per column; int8 initializers in raw_data (numpy_helper) and in int32_data (helper.make_tensor)
i8 = np.int8
xq = rng.uniform(-2, 2, (3, 8)).astype(f32)
xq[0, :4] = [0.0225, 0.0675, -0.0225, 0.1125]   # x / 0.015 is 1.5, 4.5, -1.5 and 7.5 (ties) up to float32 rounding
wq = rng.randint(-128, 128, (8, 5)).astype(i8)
g = h.make_graph(
    [
        h.make_node("QuantizeLinear", ["x", "xs", "xz"], ["xq"]),
        h.make_node("MatMulInteger", ["xq", "w", "xz", "wz"], ["acc"]),
        h.make_node("Cast", ["acc"], ["accf"], to=TP.FLOAT),
        h.make_node("Mul", ["accf", "accs"], ["y"]),
        h.make_node("QLinearMatMul", ["xq", "xs", "xz", "w", "wsc", "wzc", "ys", "yz"], ["yq"]),
        h.make_node("DequantizeLinear", ["yq", "ys", "yz"], ["yd"]),
        h.make_node("QuantizeLinear", ["x", "rs", "rz"], ["xr"], axis=0),
        h.make_node("DequantizeLinear", ["xr", "rs", "rz"], ["xrd"], axis=0),
    ],
    "quant", [vi("x", TP.FLOAT, [3, 8])],
    [vi("acc", TP.INT32, [3, 5]), vi("y", TP.FLOAT, [3, 5]), vi("yq", TP.INT8, [3, 5]), vi("yd", TP.FLOAT, [3, 5]), vi("xr", TP.INT8, [3, 8]),
     vi("xrd", TP.FLOAT, [3, 8])],
    initializer=[nh.from_array(np.array(0.015, dtype=f32), "xs"), h.make_tensor("xz", TP.INT8, [], [3]), nh.from_array(wq, "w"),
                 h.make_tensor("wz", TP.INT8, [], [-2]), nh.from_array(np.array(0.015 * 0.01, dtype=f32), "accs"),
                 nh.from_array(np.array([0.01, 0.02, 0.005, 0.03, 0.0125], dtype=f32), "wsc"), nh.from_array(np.array([-2, 0, 5, -7, 1], dtype=i8), "wzc"),
                 nh.from_array(np.array(0.4, dtype=f32), "ys"), nh.from_array(np.array(-4, dtype=i8), "yz"),
                 nh.from_array(np.array([0.01, 0.02, 0.03], dtype=f32), "rs"), h.make_tensor("rz", TP.INT8, [3], [0, -100, 100])])
save("imp_quant", g, 18, {"x": xq})

# 8. uint8 quantization with its zero points given (onnxruntime's default), which the importer reads as int8 less by 128: weights stored as uint8
# (one in a Constant), activations quantized with a uint8 zero point, both integer products; and Flatten and GlobalAveragePool
u8 = np.uint8
uw = rng.randint(0, 256, (8, 5)).astype(u8)
image = rng.uniform(-1, 1, (2, 3, 4, 5)).astype(f32)
g = h.make_graph(
    [
        h.make_node("GlobalAveragePool", ["image"], ["g"]),
        h.make_node("Flatten", ["g"], ["gf"]),
        h.make_node("Flatten", ["image"], ["f2"], axis=-2),
        h.make_node("QuantizeLinear", ["x", "xs", "xz"], ["xq"]),
        h.make_node("Constant", [], ["w"], value=nh.from_array(uw, "wv")),
        h.make_node("MatMulInteger", ["xq", "w", "xz", "wz"], ["acc"]),
        h.make_node("QLinearMatMul", ["xq", "xs", "xz", "w", "ws", "wz", "ys", "yz"], ["yq"]),
        h.make_node("DequantizeLinear", ["yq", "ys", "yz"], ["yd"]),
        h.make_node("Reshape", ["xq", "sh"], ["xq2"]),
        h.make_node("DequantizeLinear", ["xq2", "xs", "xz"], ["xd"]),
        h.make_node("DequantizeLinear", ["w", "ws", "wz"], ["wd"]),
    ],
    "uint8", [vi("x", TP.FLOAT, [3, 8]), vi("image", TP.FLOAT, [2, 3, 4, 5])],
    [vi("acc", TP.INT32, [3, 5]), vi("yd", TP.FLOAT, [3, 5]), vi("xd", TP.FLOAT, [4, 6]), vi("wd", TP.FLOAT, [8, 5]), vi("gf", TP.FLOAT, [2, 3]),
     vi("f2", TP.FLOAT, [6, 20])],
    initializer=[nh.from_array(np.array(0.015, dtype=f32), "xs"), h.make_tensor("xz", TP.UINT8, [], [131]), h.make_tensor("wz", TP.UINT8, [], [126]),
                 nh.from_array(np.array(0.01, dtype=f32), "ws"), nh.from_array(np.array(0.4, dtype=f32), "ys"), nh.from_array(np.array(7, dtype=u8), "yz"),
                 nh.from_array(np.array([4, 6], dtype=np.int64), "sh")])
save("imp_uint8", g, 18, {"x": xq, "image": image})

# 9. one element written as a scalar or in one dimension, as onnxruntime's quantizer mixes them
g = h.make_graph(
    [h.make_node("Clip", ["x", "lo", "hi"], ["c"]), h.make_node("QuantizeLinear", ["c", "s1", "z0"], ["q"]),
     h.make_node("DequantizeLinear", ["q", "s1", "z0"], ["y"])],
    "one_element", [vi("x", TP.FLOAT, [3, 8])], [vi("y", TP.FLOAT, [3, 8])],
    initializer=[nh.from_array(np.array([-0.5], dtype=f32), "lo"), nh.from_array(np.array([0.5], dtype=f32), "hi"),
                 nh.from_array(np.array([0.01], dtype=f32), "s1"), nh.from_array(np.array(-3, dtype=i8), "z0")])
save("imp_one_element", g, 18, {"x": xq})

# 10. the quantized operators (QLinearConv and the com.microsoft ones) and MaxPool on the integers, as onnxruntime's quantizer writes them in the
# QOperator format, in int8 and, with every tensor uint8, as the importer reads it
def qops(name, T, ty, zero, opset=18):
    def q(*a):  # random stored values, and the zero points moved to the type's range
        return rng.randint(np.iinfo(T).min, np.iinfo(T).max + 1, a).astype(T)
    Z = lambda v: np.array(v + zero, dtype=T)
    F = lambda v: np.array(v, dtype=f32)
    inits = {"xs": F(0.02), "xz": Z(3), "ws": F([0.004, 0.011, 0.007, 0.002]), "wz": np.array([zero + k for k in (0, 0, 0, 0)], dtype=T), "ys": F(0.11), "yz": Z(-5),
             "w": q(4, 3, 3, 3), "wd": q(3, 1, 3, 3), "wds": F(0.006), "wdz": Z(2), "bias": rng.randint(-3000, 3000, 4).astype(np.int32),
             "bs": F(0.03), "bz": Z(-7), "as": F(0.05), "az": Z(1), "ps": F(0.017), "pz": Z(4),
             "m": q(4, 5), "ms": F([0.01, 0.02, 0.003, 0.008]), "mz": np.array([zero] * 4, dtype=T), "mb": rng.randint(-2000, 2000, 4).astype(np.int32),
             "gs": F(0.09), "gz": Z(0), "ss": F(1 / 256), "sz": np.array(np.iinfo(T).min, dtype=T)}
    nodes = [
        h.make_node("QLinearConv", ["x", "xs", "xz", "w", "ws", "wz", "ys", "yz", "bias"], ["conv"], kernel_shape=[3, 3], pads=[1, 1, 1, 1], strides=[2, 1]),
        h.make_node("QLinearConv", ["x", "xs", "xz", "wd", "wds", "wdz", "ys", "yz"], ["dw"], kernel_shape=[3, 3], group=3),
        h.make_node("MaxPool", ["x"], ["most"], kernel_shape=[3, 3], strides=[2, 2], pads=[1, 1, 1, 1]),
        h.make_node("QLinearAdd", ["x", "xs", "xz", "x2", "bs", "bz", "as", "az"], ["sum"], domain="com.microsoft"),
        h.make_node("QLinearAveragePool", ["x", "xs", "xz", "ps", "pz"], ["avg"], domain="com.microsoft", kernel_shape=[3, 3], strides=[2, 2], pads=[1, 1, 1, 1]),
        h.make_node("QLinearGlobalAveragePool", ["x", "xs", "xz", "ps", "pz"], ["mean"], domain="com.microsoft"),
        h.make_node("QGemm", ["a", "xs", "xz", "m", "ms", "mz", "mb", "gs", "gz"], ["gemm"], domain="com.microsoft", transB=1),
        h.make_node("MaxPool", ["x"], ["same"], kernel_shape=[3, 3], strides=[2, 2], auto_pad="SAME_UPPER"),
        h.make_node("QLinearConv", ["x", "xs", "xz", "w", "ws", "wz", "ys", "yz"], ["lower"], kernel_shape=[3, 3], strides=[2, 2], auto_pad="SAME_LOWER"),
        h.make_node("QLinearSoftmax", ["a", "xs", "xz", "ss", "sz"], ["soft"], domain="com.microsoft", axis=1, opset=13),
    ]
    outs = {"conv": [2, 4, 3, 6], "dw": [2, 3, 3, 4], "most": [2, 3, 3, 3], "sum": [2, 3, 5, 6], "avg": [2, 3, 3, 3], "mean": [2, 3, 1, 1], "gemm": [6, 4], "soft": [6, 5], "same": [2, 3, 3, 3], "lower": [2, 4, 3, 3]}
    # the outputs through DequantizeLinear: the graph has no uint8 output
    scales = {"conv": ("ys", "yz"), "dw": ("ys", "yz"), "most": ("xs", "xz"), "sum": ("as", "az"), "avg": ("ps", "pz"), "mean": ("ps", "pz"), "gemm": ("gs", "gz"),
              "soft": ("ss", "sz"), "same": ("xs", "xz"), "lower": ("ys", "yz")}
    nodes += [h.make_node("DequantizeLinear", [n, *scales[n]], [n + "_f"]) for n in outs]
    feeds = {"xf": rng.uniform(-3, 3, (2, 3, 5, 6)).astype(f32), "x2f": rng.uniform(-3, 3, (2, 3, 5, 6)).astype(f32), "af": rng.uniform(-3, 3, (6, 5)).astype(f32)}
    nodes = [h.make_node("QuantizeLinear", [n + "f", "xs" if n != "x2" else "bs", "xz" if n != "x2" else "bz"], [n]) for n in ("x", "x2", "a")] + nodes
    g = h.make_graph(nodes, name, [vi(k, TP.FLOAT, list(v.shape)) for k, v in feeds.items()], [vi(n + "_f", TP.FLOAT, s) for n, s in outs.items()],
                     initializer=[nh.from_array(np.asarray(v), k) for k, v in inits.items()])
    m = h.make_model(g, opset_imports=[h.make_opsetid("", opset), h.make_opsetid("com.microsoft", 1)])
    m.ir_version = 8
    onnx.save(m, os.path.join(out, name + ".onnx"))
    got = ort.InferenceSession(m.SerializeToString(), providers=["CPUExecutionProvider"]).run(None, feeds)
    json.dump({"inputs": {k: arr_json(v) for k, v in feeds.items()}, "outputs": {n + "_f": arr_json(a) for n, a in zip(outs, got)}},
              open(os.path.join(out, name + ".json"), "w"))

qops("imp_qops_s8", np.int8, TP.INT8, 0)
qops("imp_qops_u8", np.uint8, TP.UINT8, 128)
qops("imp_qops_opset12", np.uint8, TP.UINT8, 128, 12)

# 7. uint8 quantization without a zero point (QuantizeLinear then gives uint8) or with a uint8 tensor as an input: refused, naming the type
g = h.make_graph([h.make_node("QuantizeLinear", ["x", "xs"], ["xq"])], "quant_uint8", [vi("x", TP.FLOAT, [3, 8])], [vi("xq", TP.UINT8, [3, 8])],
                 initializer=[nh.from_array(np.array(0.015, dtype=f32), "xs")])
save("imp_quant_uint8", g, 18, {"x": xq})
g = h.make_graph([h.make_node("DequantizeLinear", ["q", "qs", "qz"], ["d"])], "dequant_uint8", [vi("q", TP.UINT8, [4])], [vi("d", TP.FLOAT, [4])],
                 initializer=[nh.from_array(np.array(0.5, dtype=f32), "qs"), nh.from_array(np.array(128, dtype=np.uint8), "qz")])
save("imp_dequant_uint8", g, 18, {"q": np.array([0, 1, 128, 255], dtype=np.uint8)})
