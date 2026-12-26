"""Native Pulsar2 builds of one-node linear layers, for ``linear_gen.py``.

Usage::

    linear_sweep.py build ROOT K,N[,SEED[,AMP[,ROWS[,CORES[,BITS]]]]] ...   # four builds at a time
    linear_sweep.py fixture ROOT OUT.json.gz          # what the tests compare with
    linear_sweep.py device ROOT K,N[,SEED[,AMP[,ROWS[,CORES[,BITS]]]]] ...  # native against generated, on the card

``build`` compiles ``y = MatMul(x [ROWS, K], w [K, N])`` with Pulsar2
(``pulsar2:7.0-lite``, AX650, NPU1 or NPU3, MinMax) into
``ROOT/[u16][r<ROWS>]k<K>n<N>_s<SEED>_a<AMP>_npu<CORES>/out``: weights uniform +-0.1 from
``default_rng(SEED)``, four calibration samples uniform +-AMP from
``RandomState(SEED)``. A build takes about 25 s. The container runs as its
default user (the compiler's licence check needs it) and hands the files to
the caller at the end. It stops when ``ROOT`` has under 25 GB free.

``fixture`` writes, for every build ``linear_gen`` covers, the shape, the
seed, the scales and zero points Pulsar2 chose, and SHA-256 of each
decompressed queue, of ``npu_params``, of the blob's fields and of the model
without the blob (``tools/axera/tests/data/linear_gen_natives.json.gz``).
``match`` says how far the generated queues agree: ``equal``, ``no_delay``
(equal without the ``a4`` delays) or ``own`` (another schedule).

``device`` runs a native build and the generated model of the same weights and
calibration on the card (``AXCL_LXD_VM``) and compares the output bits.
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
from collections import Counter
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

IMAGE = "pulsar2:7.0-lite"
MIN_FREE = 25 << 30
NAME = re.compile(r"(u16)?(?:r(\d+))?k(\d+)n(\d+)_s(\d+)_a(\d+)_npu([13])$")


def case_name(k, n, seed=1, amp=1, rows=1, cores=1, bits=8) -> str:
    wide = "u16" if bits == 16 else ""
    return f"{wide}{f'r{rows}' if rows > 1 else ''}k{k}n{n}_s{seed}_a{amp}_npu{cores}"


def parse_name(name: str) -> tuple[int, ...] | None:
    """``(k, n, seed, amp, rows, cores, bits)`` of a build directory, or None."""
    m = NAME.match(name)
    if not m:
        return None
    wide, rows, *case, cores = m.groups()
    return (*map(int, case), int(rows or 1), int(cores), 16 if wide else 8)


def weights(k: int, n: int, seed: int) -> np.ndarray:
    return np.random.default_rng(seed).uniform(-0.1, 0.1, (k, n)).astype(np.float32)


def build(root: str, k: int, n: int, seed=1, amp=1, rows=1, cores=1, bits=8):
    """``(name, return code, seconds)``; ``-1`` when the disk is too full."""
    name = case_name(k, n, seed, amp, rows, cores, bits)
    wd = os.path.join(root, name)
    if os.path.exists(os.path.join(wd, "out", "compiled.axmodel")):
        return name, 0, 0.0
    st = os.statvfs(root)
    if st.f_bavail * st.f_frsize < MIN_FREE:
        return name, -1, 0.0
    for d in ("dataset", "config", "out"):
        os.makedirs(os.path.join(wd, d), exist_ok=True)
    w = weights(k, n, seed)
    graph = helper.make_graph(
        [helper.make_node("MatMul", ["x", "w"], ["y"])],
        "g",
        [helper.make_tensor_value_info("x", TensorProto.FLOAT, [rows, k])],
        [helper.make_tensor_value_info("y", TensorProto.FLOAT, [rows, n])],
        [numpy_helper.from_array(w, "w")],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    onnx.save(model, os.path.join(wd, "t.onnx"))
    rng = np.random.RandomState(seed)
    with tarfile.open(os.path.join(wd, "dataset", "x.tar"), "w") as tar:
        for i in range(4):
            buf = io.BytesIO()
            np.save(buf, rng.uniform(-amp, amp, (rows, k)).astype(np.float32))
            info = tarfile.TarInfo(f"{i}.npy")
            info.size = len(buf.getvalue())
            buf.seek(0)
            tar.addfile(info, buf)
    config = {
        "model_type": "ONNX",
        "npu_mode": f"NPU{cores}",
        "quant": {
            "input_configs": [
                {
                    "tensor_name": "x",
                    "calibration_dataset": "./dataset/x.tar",
                    "calibration_format": "Numpy",
                    "calibration_size": 4,
                }
            ],
            "calibration_method": "MinMax",
            "precision_analysis": False,
        },
        "compiler": {"check": 0},
    }
    if bits == 16:
        config["quant"]["layer_configs"] = [
            {"op_types": ["FullyConnected"], "data_type": "U16"}
        ]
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
        + [
            "--name",
            f"linear-{name}-{os.getpid()}",
            "-v",
            f"{os.path.abspath(wd)}:/data",
        ]
        + ["--entrypoint", "/bin/sh", IMAGE, "-c", cmd],
        capture_output=True,
        text=True,
        check=False,
    )
    with open(os.path.join(wd, "build.log"), "w") as f:
        f.write(proc.stdout + proc.stderr)
    return name, proc.returncode, time.time() - start


def without_delays(raw: bytes) -> bytes:
    """A decompressed queue without its ``a4`` delays and end padding."""
    recs = [raw[i : i + 8] for i in range(0, len(raw), 8)]
    return b"".join(r for r in recs if r[0] not in (0xA4, 0))


def device(root: str, cases: list[tuple[int, ...]], inputs: int = 4) -> int:
    import linear_gen as lg
    import pulsar2_docker as pd

    bad = 0
    for case in cases:
        k, n, *rest = case
        seed, amp, rows, cores, bits = (*rest, *(1, 1, 1, 1, 8)[len(rest) :])
        d = os.path.join(root, case_name(k, n, seed, amp, rows, cores, bits))
        path = os.path.join(d, "generated.axmodel")
        model = lg.build_model(
            weights(k, n, seed), **calibration(d), rows=rows, cores=cores, bits=bits
        )
        onnx.save(model, path)
        native = os.path.join(d, "out", "compiled.axmodel")
        rng = np.random.default_rng(5)
        batch = [
            {"x": rng.uniform(-amp, amp, (rows, k)).astype(np.float32).tobytes()}
            for _ in range(inputs)
        ]
        runs = [pd.run_on_device_batch(p, batch) for p in (native, path)]
        error = next((r.error for r in runs[0] + runs[1] if r.error), None)
        if error:
            print("device error:", error[-300:])
        same = sum(
            not a.error
            and not b.error
            and a.outputs[0] == b.outputs[0]
            and len(a.outputs[0]) == 4 * n * rows
            for a, b in zip(*runs, strict=True)
        )
        bad += same != inputs
        print(
            f"{rows} x {k} x {n}, {cores} core(s), {bits} bits: {same}/{inputs} outputs bit-identical",
            flush=True,
        )
    return 1 if bad else 0


def _sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def model_rest(m: onnx.ModelProto) -> bytes:
    """The model without the blob's bytes and length."""
    import misc_op_record_emit as mre

    c = onnx.ModelProto()
    c.CopyFrom(m)
    init = mre.mcode_initializer(c)
    init.raw_data = b""
    init.dims[0] = 0
    for v in c.graph.value_info:
        if v.name == init.name:
            v.type.tensor_type.shape.dim[0].dim_value = 0
    return c.SerializeToString(deterministic=True)


def describe(m: onnx.ModelProto) -> dict:
    """The hashes ``fixture`` stores and the tests recompute."""
    import graph_stitch as gs
    import misc_op_record_emit as mre
    import short_unit_codec as suc

    mc = bytes(mre.mcode_initializer(m).raw_data)
    segs = suc.decode_segments(mc)
    recs = gs.records(segs[0])
    lo, hi = gs.slot_table(recs)
    par = next(i for i in m.graph.initializer if i.name == "npu_params")
    blob = {k: v for k, v in gs.parse_blob(mc).items() if k != "streams"}
    return {
        "segs": [_sha(s) for s in segs],
        "no_delay": [_sha(without_delays(s)) for s in segs],
        "slot_table": [gs._val(r) for r in recs[lo:hi]],
        "params": _sha(bytes(par.raw_data)),
        "rest": _sha(model_rest(m)),
        "blob": _sha(json.dumps(blob, sort_keys=True).encode()),
        "file": _sha(m.SerializeToString(deterministic=True)),
    }


def calibration(build_dir: str) -> dict:
    """Scales and zero points of ``x`` and ``y`` in a native build."""
    path = os.path.join(build_dir, "out", "quant", "quant_axmodel.json")
    with open(path) as f:
        q = json.load(f)
    key = next(k for k, v in q["tensor_configs"].items() if "x" in v)
    cfg, values = q["tensor_configs"][key], q["values"]
    sc = {t: values[str(cfg[t]["hash"])] for t in "xy"}
    return {
        "s_x": float(sc["x"]["scale"][0]),
        "zp_x": int(sc["x"]["zero_point"][0]),
        "s_y": float(sc["y"]["scale"][0]),
        "zp_y": int(sc["y"]["zero_point"][0]),
    }


def _fixture_entry(d: str) -> dict:
    """What ``fixture`` stores for the native build in ``d``."""
    import graph_stitch as gs
    import linear_gen as lg

    k, n, seed, _, rows, cores, bits = parse_name(os.path.basename(d))
    cal, w = calibration(d), weights(k, n, seed)
    want = describe(gs.load_model(os.path.join(d, "out", "compiled.axmodel")))
    got = describe(lg.build_model(w, **cal, rows=rows, cores=cores, bits=bits))
    if sorted(got["slot_table"]) == sorted(want["slot_table"]):
        got = describe(
            lg.build_model(
                w,
                slot_table=want["slot_table"],
                **cal,
                rows=rows,
                cores=cores,
                bits=bits,
            )
        )
    match = "own"
    if got["segs"] == want["segs"]:
        match = "equal"
    elif got["no_delay"] == want["no_delay"]:
        match = "no_delay"
    return {
        "k": k,
        "n": n,
        "seed": seed,
        "match": match,
        "rows": rows,
        "cores": cores,
        "bits": bits,
        **cal,
        **want,
        "same_data": all(got[f] == want[f] for f in ("params", "rest", "blob")),
        "file_equal": got["file"] == want["file"],
    }


def fixture(root: str, out: str) -> int:
    import linear_gen as lg

    dirs = []
    for name in sorted(os.listdir(root)):
        m, d = parse_name(name), os.path.join(root, name)
        built = os.path.exists(os.path.join(d, "out", "compiled.axmodel"))
        if m and built and lg.K_MIN[m[6]] <= m[0] <= lg.K_MAX:
            dirs.append(d)
    with ProcessPoolExecutor(6) as pool:
        entries = list(pool.map(_fixture_entry, dirs, chunksize=4))
    with gzip.GzipFile(out, "wb", mtime=0) as f:
        f.write(json.dumps(entries, sort_keys=True).encode())
    count = dict(Counter(e["match"] for e in entries))
    differ = sum(not e["same_data"] for e in entries)
    same = sum(e["file_equal"] for e in entries)
    print(f"{len(entries)} builds, queues {count}, {same} byte-identical files,")
    print(f"{differ} with another npu_params, wrapper or blob fields")
    return 1 if differ else 0


def main(argv: list[str]) -> int:
    if len(argv) >= 3 and argv[0] == "build":
        cases = [tuple(int(v) for v in a.split(",")) for a in argv[2:]]

        def job(item):
            index, case = item
            time.sleep(2 * (index % 4))  # stagger container starts
            return build(argv[1], *case)

        failed = 0
        with ThreadPoolExecutor(int(os.environ.get("AXERA_BUILDS", "4"))) as pool:
            for name, code, dt in pool.map(job, enumerate(cases)):
                failed += code != 0
                what = (
                    "ok"
                    if code == 0
                    else "disk too full"
                    if code < 0
                    else f"failed ({code})"
                )
                print(name, what, f"{dt:.0f}s", flush=True)
        return 1 if failed else 0
    if len(argv) >= 3 and argv[0] == "device":
        return device(argv[1], [tuple(int(v) for v in a.split(",")) for a in argv[2:]])
    if len(argv) == 3 and argv[0] == "fixture":
        return fixture(argv[1], argv[2])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
