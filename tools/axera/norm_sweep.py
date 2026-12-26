"""Native Pulsar2 builds of elementwise ops, norms, SiLU, Softmax and MatMul, for
``norm_gen.py`` and ``matmul_gen.py``.

Usage::

    norm_sweep.py build ROOT OP,ROWS,K[,SEED[,AMP[,BITS[,CORES]]]] ...   # two builds at a time

    norm_sweep.py device ROOT NAME ...   # native against generated, on the card
    norm_sweep.py fixture OUT.json.gz ROOT ...   # what the tests compare with

``AMP`` is in percent. ``OP`` is ``add`` and ``mul`` of two inputs,
``square``, ``mean`` (last axis, kept), ``sqrt``, ``addc`` (a constant scalar),
``divrow`` (``[R, K] / [R, 1]``), ``mulc`` (a constant ``[K]``), ``matmul<N>`` (two
activations, ``[R, K]`` by ``[K, N]``), ``softmax`` (last axis), ``silu``, ``gate``
(``silu(a) * b``), ``split`` (the norm of ``a [R, K]`` and ``c [R, 1]`` together), or ``rms``:
``y = x / sqrt(mean(x * x) + eps) * g`` with constants ``eps`` and ``g [K]``, the
form of PLaMo's norms. Each goes to ``ROOT/<op>_r<R>k<K>_s<SEED>_a<AMP>_b<BITS>_npu<CORES>``.
"""

from __future__ import annotations

import gzip
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import time
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

IMAGE = "pulsar2:7.0-lite"
MIN_FREE = 25 << 30
EPS = 1e-6
NAME = re.compile(r"([a-z]+[0-9]*)_r(\d+)k(\d+)_s(\d+)_a(\d+)_b(\d+)_npu([13])$")


def case_name(op, rows, k, seed=1, amp=100, bits=16, cores=1) -> str:
    return f"{op}_r{rows}k{k}_s{seed}_a{amp}_b{bits}_npu{cores}"


def parse_name(name: str) -> tuple | None:
    m = NAME.match(name)
    return (m[1], *map(int, m.groups()[1:])) if m else None


def gamma(k: int, seed: int) -> np.ndarray:
    """The constant ``g`` (or ``mulc``'s factor)."""
    return np.random.default_rng(seed).uniform(0.2, 1.8, k).astype(np.float32)


def graph(op: str, rows: int, k: int, seed: int) -> tuple[list, dict, dict, dict]:
    """``(nodes, constants, inputs, outputs)``."""
    node, x, row = helper.make_node, [rows, k], [rows, 1]
    axes = {"axes": np.array([-1], np.int64)}
    mean = {"keepdims": 1}
    if op in ("add", "mul"):
        kind = op.capitalize()
        return [node(kind, ["a", "b"], ["y"])], {}, {"a": x, "b": x}, {"y": x}
    if op == "square":
        return [node("Mul", ["a", "a"], ["y"])], {}, {"a": x}, {"y": x}
    if op == "mean":
        return (
            [node("ReduceMean", ["a", "axes"], ["y"], **mean)],
            axes,
            {"a": x},
            {"y": row},
        )
    if op == "sqrt":
        return [node("Sqrt", ["p"], ["y"])], {}, {"p": x}, {"y": x}
    if op == "addc":
        c = {"c": np.float32(0.25)}
        return [node("Add", ["a", "c"], ["y"])], c, {"a": x}, {"y": x}
    if op == "divrow":
        return [node("Div", ["a", "p"], ["y"])], {}, {"a": x, "p": row}, {"y": x}
    if op == "mulc":
        g = {"g": gamma(k, seed)}
        return [node("Mul", ["a", "g"], ["y"])], g, {"a": x}, {"y": x}
    if op == "rms":
        nodes = [
            node("Mul", ["a", "a"], ["sq"]),
            node("ReduceMean", ["sq", "axes"], ["mean"], **mean),
            node("Add", ["mean", "eps"], ["var"]),
            node("Sqrt", ["var"], ["rt"]),
            node("Div", ["a", "rt"], ["unit"]),
            node("Mul", ["unit", "g"], ["y"]),
        ]
        const = {"eps": np.float32(EPS), "g": gamma(k, seed)}
        return nodes, const | axes, {"a": x}, {"y": x}
    if op.startswith("matmul"):
        return (
            [node("MatMul", ["a", "b"], ["y"])],
            {},
            {"a": x, "b": [k, int(op[6:])]},
            {"y": [rows, int(op[6:])]},
        )
    if op == "softmax":
        return [node("Softmax", ["a"], ["y"], axis=-1)], {}, {"a": x}, {"y": x}
    if op == "split":  # the norm of [a, c], one channel (c) apart
        nodes = [
            node("Mul", ["a", "a"], ["sq"]),
            node("ReduceMean", ["sq", "axes"], ["mean"], **mean),
            node("Mul", ["mean", "k"], ["sum"]),
            node("Mul", ["c", "c"], ["sqc"]),
            node("Add", ["sum", "sqc"], ["all"]),
            node("Div", ["all", "h"], ["ms"]),
            node("Add", ["ms", "eps"], ["var"]),
            node("Sqrt", ["var"], ["rt"]),
            node("Div", ["a", "rt"], ["unit"]),
            node("Mul", ["unit", "g"], ["y"]),
            node("Div", ["c", "rt"], ["unitc"]),
            node("Mul", ["unitc", "gc"], ["yc"]),
        ]
        const = {"eps": np.float32(EPS), "k": np.float32(k), "h": np.float32(k + 1)}
        const |= {"g": gamma(k, seed), "gc": gamma(1, seed + 1) + 1}
        return nodes, const | axes, {"a": x, "c": row}, {"y": x, "yc": row}
    # Pulsar2's own Silu node, which it makes of x * sigmoid(x) in a PLaMo layer (not
    # in a model of those two nodes alone)
    if op == "silu":
        return [node("Silu", ["a"], ["y"])], {}, {"a": x}, {"y": x}
    if op == "gate":
        nodes = [node("Silu", ["a"], ["act"]), node("Mul", ["act", "b"], ["y"])]
        return nodes, {}, {"a": x, "b": x}, {"y": x}
    raise ValueError(f"unknown op {op}")


def sample(name: str, shape, amp: int, rng) -> np.ndarray:
    """Input data; ``p`` is a positive tensor. Rows get different sizes."""
    a = amp / 100
    lo, hi = (0.1 * a, a) if name == "p" else (-a, 0.8 * a)
    if name == "c":
        lo, hi = -4 * a, a
    x = rng.uniform(lo, hi, shape)
    if name != "p" and shape[0] > 1:
        x *= np.linspace(0.5, 1, shape[0])[:, None]
    return x.astype(np.float32)


def build(root: str, op: str, rows: int, k: int, seed=1, amp=100, bits=16, cores=1):
    """``(name, return code, seconds)``; ``-1`` when the disk is too full."""
    name = case_name(op, rows, k, seed, amp, bits, cores)
    wd = os.path.join(root, name)
    if os.path.exists(os.path.join(wd, "out", "compiled.axmodel")):
        return name, 0, 0.0
    st = os.statvfs(root)
    if st.f_bavail * st.f_frsize < MIN_FREE:
        return name, -1, 0.0
    for d in ("dataset", "config", "out"):
        os.makedirs(os.path.join(wd, d), exist_ok=True)
    nodes, const, ins, outs = graph(op, rows, k, seed)
    vi = helper.make_tensor_value_info
    g = helper.make_graph(
        nodes,
        "g",
        [vi(n, TensorProto.FLOAT, s) for n, s in ins.items()],
        [vi(n, TensorProto.FLOAT, s) for n, s in outs.items()],
        [numpy_helper.from_array(np.asarray(v), n) for n, v in const.items()],
    )
    model = helper.make_model(g, opset_imports=[helper.make_opsetid("", 18)])
    model.ir_version = 8
    onnx.save(model, os.path.join(wd, "t.onnx"))
    rng, inputs = np.random.default_rng(seed), []
    for n, s in ins.items():
        with tarfile.open(os.path.join(wd, "dataset", f"{n}.tar"), "w") as tar:
            for i in range(4):
                buf = io.BytesIO()
                np.save(buf, sample(n, s, amp, rng))
                info = tarfile.TarInfo(f"{i}.npy")
                info.size = len(buf.getvalue())
                buf.seek(0)
                tar.addfile(info, buf)
        inputs.append(
            {
                "tensor_name": n,
                "calibration_dataset": f"./dataset/{n}.tar",
                "calibration_format": "Numpy",
                "calibration_size": 4,
            }
        )
    quant = {
        "input_configs": inputs,
        "calibration_method": "MinMax",
        "precision_analysis": False,
    }
    if bits == 16:
        types = ["Mul", "Add", "Div", "Sqrt", "ReduceMean", "MatMul", "Softmax"]
        types += ["Silu"] if op in ("silu", "gate") else []
        quant["layer_configs"] = [{"op_types": types, "data_type": "U16"}]
    config = {
        "model_type": "ONNX",
        "npu_mode": f"NPU{cores}",
        "quant": quant,
        "compiler": {"check": 0},
    }
    with open(os.path.join(wd, "config", "step.json"), "w") as f:
        json.dump(config, f)
    cmd = (
        "pulsar2 build --target_hardware AX650 --input t.onnx --output_dir out "
        "--config config/step.json; rc=$?; "
        f"chown -R {os.getuid()}:{os.getgid()} /data; exit $rc"
    )
    start = time.time()
    proc = subprocess.run(
        ["docker", "run", "--rm", "--memory", "6g"]
        + ["--name", f"norm-{name}-{os.getpid()}", "-v", f"{os.path.abspath(wd)}:/data"]
        + ["--entrypoint", "/bin/sh", IMAGE, "-c", cmd],
        capture_output=True,
        text=True,
        check=False,
    )
    with open(os.path.join(wd, "build.log"), "w") as f:
        f.write(proc.stdout + proc.stderr)
    return name, proc.returncode, time.time() - start


def calibration(build_dir: str) -> dict:
    """``{tensor: (scale, zero point)}`` Pulsar2 chose in a native build."""
    with open(os.path.join(build_dir, "out", "quant", "quant_axmodel.json")) as f:
        q = json.load(f)
    out = {}
    for tensors in q["tensor_configs"].values():
        for t, c in tensors.items():
            v = q["values"].get(str(c["dominator"])) or q["values"][str(c["hash"])]
            out[t] = (float(v["scale"][0]), int(v["zero_point"][0]))
    return out


def generated(name: str, cal: dict, **kw) -> onnx.ModelProto:
    """The template-less model of a native build's shape, constants and calibration."""
    import norm_gen as ng

    op, rows, k, seed, _, _, cores = parse_name(name)
    if op == "rms":
        return ng.rms_model(k, gamma(k, seed), EPS, cal, rows, cores, **kw)
    if op.startswith("matmul"):
        import matmul_gen as mg

        return mg.matmul_model(rows, k, int(op[6:]), cal, cores=cores, **kw)
    if op in ("add", "mul", "silu", "gate"):
        return ng.flat_model(op.capitalize(), [rows, k], cal, cores=cores, **kw)
    if op == "split":
        g_c = gamma(1, seed + 1) + 1
        return ng.split_model(k, gamma(k, seed), g_c, EPS, cal, rows, cores, **kw)
    if op == "softmax":
        return ng.softmax_model(k, cal, rows, cores, **kw)
    raise ValueError(f"{op} is not generated as a model of its own")


def device(root: str, names: list[str], inputs: int = 3) -> int:
    import graph_stitch as gs
    import pulsar2_docker as pd

    bad = 0
    for name in names:
        op, rows, k, seed, amp, _, _ = parse_name(name)
        d = os.path.join(root, name)
        path = os.path.join(d, "generated.axmodel")
        native = os.path.join(d, "out", "compiled.axmodel")
        kw = {}
        if op in ("silu", "gate"):  # own segments give other bits where f is curved
            kw["segments"] = table_segments(gs.load_model(native))
        onnx.save(generated(name, calibration(d), **kw), path)
        _, _, shapes, outs = graph(op, rows, k, seed)
        sizes = [4 * int(np.prod(outs[n])) for n in sorted(outs)]
        rng, same = np.random.default_rng(77), 0
        for _ in range(inputs):
            x = {n: sample(n, s, amp, rng).tobytes() for n, s in shapes.items()}
            a, b = (pd.run_on_device_with_inputs(p, x) for p in (native, path))
            if a.error or b.error:
                print(name, "device error:", (a.error or b.error)[-300:], flush=True)
                break
            same += a.outputs == b.outputs and [len(o) for o in b.outputs] == sizes
        bad += same != inputs
        print(f"{name}: {same}/{inputs} outputs bit-identical", flush=True)
    return 1 if bad else 0


def _sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def describe(m: onnx.ModelProto) -> dict:
    """What ``fixture`` stores of a model and the tests recompute."""
    import graph_stitch as gs
    import misc_op_record_emit as mre
    import short_unit_codec as suc

    segs = suc.decode_segments(bytes(mre.mcode_initializer(m).raw_data))
    recs = gs.records(segs[0])
    lo, hi = gs.slot_table(recs)
    par = next(i for i in m.graph.initializer if i.name == "npu_params")
    return {
        "segs": [_sha(s) for s in segs],
        "slot_table": [gs._val(r) for r in recs[lo:hi]],
        "params": _sha(bytes(par.raw_data)),
        "order": list(m.graph.node[0].input),
    }


def table_segments(m: onnx.ModelProto) -> tuple[list[int], list[int]]:
    """Starts and scales of the segments of the first table job of a model."""
    import graph_stitch as gs
    import misc_op_record_emit as mre
    import short_unit_codec as suc

    for seg in suc.decode_segments(bytes(mre.mcode_initializer(m).raw_data)):
        regs = {}
        for r in gs.records(seg):
            verb, reg, val = r[0], gs._reg(r), gs._val(r)
            if verb == gs.A1:
                regs[reg] = val
            if verb == gs.A9 and regs.get(0x1BE0) == 0x88:
                starts = [regs.get(0x1960 + 16 * i, 0) >> 16 for i in range(16)]
                return starts, [regs[0x1860 + 16 * i] for i in range(16)]
    raise ValueError("no table job")


def fixture(roots: list[str], out: str) -> int:
    import graph_stitch as gs

    entries = []
    kinds = ("rms", "add", "mul", "softmax", "split", "silu", "gate")
    for d in sorted(
        (os.path.join(r, n) for r in roots for n in os.listdir(r)), key=os.path.basename
    ):
        name = os.path.basename(d)
        case, native = parse_name(name), os.path.join(d, "out", "compiled.axmodel")
        if not case or case[0] not in kinds or case[2] < 2:
            continue
        if not os.path.exists(native):
            continue
        model = gs.load_model(native)
        want, cal = describe(model), calibration(d)
        kw = {} if case[0] in ("rms", "softmax") else {"order": tuple(want["order"])}
        more = {}
        if case[0] in ("silu", "gate"):
            kw["segments"] = more["segments"] = table_segments(model)
        got = describe(generated(name, cal, **kw))
        if sorted(got["slot_table"]) == sorted(want["slot_table"]):
            kw["slot_table"] = want["slot_table"]
            got = describe(generated(name, cal, **kw))
        match = "equal" if got == want else "own"
        entries.append({"name": name, "cal": cal, "match": match, **more, **want})
    with gzip.GzipFile(out, "wb", mtime=0) as f:
        f.write(json.dumps(entries, sort_keys=True).encode())
    print(f"{len(entries)} builds, {sum(e['match'] == 'equal' for e in entries)} equal")
    return 0


def main(argv: list[str]) -> int:
    if len(argv) >= 3 and argv[0] == "build":
        cases = [(a.split(",")[0], *map(int, a.split(",")[1:])) for a in argv[2:]]
        failed = 0
        with ThreadPoolExecutor(2) as pool:
            for name, code, dt in pool.map(lambda c: build(argv[1], *c), cases):
                failed += code != 0
                print(
                    name,
                    "ok" if code == 0 else f"failed ({code})",
                    f"{dt:.0f}s",
                    flush=True,
                )
        return 1 if failed else 0
    if len(argv) >= 3 and argv[0] == "device":
        return device(argv[1], argv[2:])
    if len(argv) >= 3 and argv[0] == "fixture":
        return fixture(argv[2:], argv[1])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
