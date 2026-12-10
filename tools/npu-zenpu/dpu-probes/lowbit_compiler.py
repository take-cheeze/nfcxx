"""Compiler path: [1, S, K] x W [K, N] with W as int4 (baseline), u2 / u1 palette Consts (the int4 graph with its Const
repacked into OpenVINO's u2 / u1), and int8 / int4 weights with a fraction of zeros (sparse compression?).
python lowbit_compiler.py S K N mode,...   modes: i4, u2, u2m (u2 packed MSB-first), u2z (u2 with a u2 zero point),
u1, u1m, i8, i8z50 / i8z75 / i8z90 (that fraction of zeros), i4z50, i4z75. See RESEARCH.md, "Fewer weight bits, sparse
weights"."""
import os
import sys
import time

import numpy as np
from onnx import TensorProto as TP
from onnx import helper as h
from onnx import numpy_helper as nh

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))  # ov_ir, zenpu
import ov_ir  # noqa: E402
import zenpu  # noqa: E402

ov_ir.TYPES[125] = ("u2", "U2", np.uint8)
ov_ir.TYPES[126] = ("u1", "U1", np.uint8)
REPACK = {}
orig_const = ov_ir.Writer.const


def const(self, array, etype=None, name=None, packed=None):
    if packed is None and REPACK.get("zp") and array is not None and np.asarray(array).dtype == np.uint8 and np.asarray(array).size == N:
        z = np.asarray(array).reshape(-1).astype(np.uint16).reshape(-1, 4)
        raw = np.bitwise_or.reduce(z << np.array([0, 2, 4, 6], np.uint16), axis=1).astype(np.uint8).tobytes()
        return orig_const(self, None, 125, name, packed=(np.asarray(array).shape, raw))
    if packed is not None and REPACK.get("mode"):
        shape, _ = packed
        codes = REPACK["codes"].reshape(-1)  # in [K, N] order, unsigned
        bits, msb = REPACK["bits"], REPACK["msb"]
        per = 8 // bits
        c = codes.reshape(-1, per).astype(np.uint16)
        sh = [(per - 1 - i) * bits if msb else i * bits for i in range(per)]
        raw = np.bitwise_or.reduce(c << np.array(sh, np.uint16), axis=1).astype(np.uint8).tobytes()
        return orig_const(self, None, 125 if bits == 2 else 126, name, packed=(shape, raw))
    return orig_const(self, array, etype, name, packed)


ov_ir.Writer.const = const
S, K, N = (int(a) for a in sys.argv[1:4])
modes = sys.argv[4].split(",")
rng = np.random.default_rng(3)
dev = zenpu.Device()
x = (rng.standard_normal((1, S, K)) * 0.5).astype(np.float16)
scale = (rng.uniform(0.5, 1.5, N) * 0.01).astype(np.float32)


def model(mode):
    """(onnx model, reference weight matrix [K, N] fp32)."""
    REPACK.clear()
    zero = 0.0
    if mode.startswith("i8") or mode.startswith("i4"):
        zero = {"z50": 0.5, "z75": 0.75, "z90": 0.9}.get(mode[2:], 0.0)
    if mode.startswith("i8"):
        Wq = rng.integers(-127, 128, (K, N)).astype(np.int8)
        Wq[rng.random((K, N)) < zero] = 0
        nodes = [h.make_node("Cast", ["Wq"], ["Wf"], to=TP.FLOAT16), h.make_node("Mul", ["Wf", "ws"], ["W"]),
                 h.make_node("MatMul", ["x", "W"], ["y"])]
        g = h.make_graph(nodes, "m", [h.make_tensor_value_info("x", TP.FLOAT16, [1, S, K])],
                         [h.make_tensor_value_info("y", TP.FLOAT16, [1, S, N])],
                         [nh.from_array(Wq, "Wq"), nh.from_array(scale.astype(np.float16).reshape(1, N), "ws")])
        m = h.make_model(g, opset_imports=[h.make_opsetid("", 17)])
        m.ir_version = 9
        return m, Wq.astype(np.float32) * scale
    if mode.startswith("i4"):
        Wq = rng.integers(-8, 8, (K, N)).astype(np.int8)
        Wq[rng.random((K, N)) < zero] = 0
        ref = Wq.astype(np.float32) * scale
    else:
        bits = 2 if mode.startswith("u2") else 1
        codes = rng.integers(0, 1 << bits, (K, N)).astype(np.uint8)
        REPACK.update(mode=mode, codes=codes, bits=bits, msb=mode.endswith("m"), zp=mode.endswith("z"))
        Wq = np.zeros((K, N), np.int8)
        ref = (codes.astype(np.float32) - (2 if mode.endswith("z") else 0)) * scale
    f = Wq.reshape(-1)
    packed = ((f[0::2] & 15) | ((f[1::2] & 15) << 4)).astype(np.uint8)
    zin = ["zp"] if REPACK.get("zp") else []
    nodes = [h.make_node("DequantizeLinear", ["Wq4", "ws"] + zin, ["W32"], axis=1), h.make_node("Cast", ["W32"], ["W"], to=TP.FLOAT16),
             h.make_node("MatMul", ["x", "W"], ["y"])]
    g = h.make_graph(nodes, "m", [h.make_tensor_value_info("x", TP.FLOAT16, [1, S, K])],
                     [h.make_tensor_value_info("y", TP.FLOAT16, [1, S, N])],
                     [h.make_tensor("Wq4", TP.INT4, [K, N], packed.tobytes(), raw=True), nh.from_array(scale, "ws")]
                     + ([nh.from_array(np.full(N, 2, np.uint8), "zp")] if REPACK.get("zp") else []))
    m = h.make_model(g, opset_imports=[h.make_opsetid("", 21)])
    m.ir_version = 10
    return m, ref


graphs = {}
for mode in modes:
    m, ref = model(mode)
    try:
        xml, wts, io = ov_ir.to_ir(m)
        blob = dev.compile(xml, wts, ov_ir.build_flags(io)).native()
    except Exception as err:  # noqa: BLE001
        print("%-6s COMPILE FAILED: %s" % (mode, str(err)[:300]), flush=True)
        continue
    g = dev.graph(blob)
    np.copyto(g.inputs[next(iter(g.inputs))], x.reshape(g.inputs[next(iter(g.inputs))].shape))
    try:
        g.run()
    except Exception as err:  # noqa: BLE001
        print("%-6s RUN FAILED: %s" % (mode, err), flush=True)
        continue
    y = np.asarray(next(iter(g.outputs.values())), np.float32).reshape(S, N)
    r = x.reshape(S, K).astype(np.float32) @ ref
    print("%-6s blob %.1f MB, rel error %.5f" % (mode, len(blob) / 1e6, np.abs(y - r).max() / np.abs(r).max()), flush=True)
    graphs[mode] = g
for rep in range(3):
    times = {m: [] for m in graphs}
    for _ in range(200):
        for m, g in graphs.items():
            t = time.perf_counter()
            g.run()
            times[m].append(time.perf_counter() - t)
    print("  ".join("%s %.3f" % (m, 1e3 * np.median(ts)) for m, ts in times.items()) + " ms", flush=True)
