"""pytest plugin (golden-gen/record.sh): record calls into tiny_emit / transpose_fields / reducesum_decode as golden cases."""
import atexit
import functools
import gzip
import hashlib
import json
import os
import sys

OUT = os.environ["REC_OUT"]
AX = os.path.join(os.environ["ONNXSIM"], "scripts", "axera")
sys.path.insert(0, AX)
MAX_BLOB = 64 * 1024
OK_PER_FN, ERR_PER_FN = 6, 3
cases, seen, counts = [], set(), {}
os.makedirs(os.path.join(OUT, "blobs"), exist_ok=True)


class Skip(Exception):
    pass


def enc(v):
    if isinstance(v, (bytes, bytearray)):
        v = bytes(v)
        if len(v) > MAX_BLOB:
            raise Skip
        h = hashlib.sha256(v).hexdigest()[:16]
        p = os.path.join(OUT, "blobs", h + ".bin.gz")
        if not os.path.exists(p):
            with gzip.GzipFile(p, "wb", mtime=0) as f:
                f.write(v)
        return {"blob": h}
    if isinstance(v, bool) or v is None or isinstance(v, (int, str)):
        return v
    if isinstance(v, float):
        return {"f": v.hex()}
    if isinstance(v, (list, tuple)):
        return [enc(x) for x in v]
    if isinstance(v, set):
        return {"set": [enc(x) for x in v]}
    if isinstance(v, dict):
        return {"dict": [[enc(k), enc(x)] for k, x in v.items()]}
    import numpy as np
    if isinstance(v, np.floating):
        return {"f": float(v).hex()}
    if isinstance(v, np.integer):
        return int(v)
    raise Skip


def res(v):
    if isinstance(v, (bytes, bytearray)):
        return {"sha256": hashlib.sha256(bytes(v)).hexdigest(), "len": len(v)}
    return enc(v)


def wrap(modname, name, fn):
    @functools.wraps(fn)
    def w(*a, **k):
        try:
            args = enc(list(a)); kwargs = enc(dict(k))
        except Exception:  # noqa: BLE001
            return fn(*a, **k)
        try:
            out = fn(*a, **k)
        except Exception as e:  # noqa: BLE001
            rec = {"error": type(e).__name__}
            kind = "err"
            exc = e
        else:
            exc = None
            try:
                rec = {"result": res(out)}
            except Exception:  # noqa: BLE001
                return out
            kind = "ok"
        key = json.dumps([modname, name, args, kwargs], sort_keys=True)
        cap = OK_PER_FN if kind == "ok" else ERR_PER_FN
        if key not in seen and counts.get((name, kind), 0) < cap:
            seen.add(key)
            counts[(name, kind)] = counts.get((name, kind), 0) + 1
            cases.append({"module": modname, "fn": name, "args": args, "kwargs": kwargs, **rec})
        if exc is not None:
            raise exc
        return out
    return w


def pytest_configure(config):
    import reducesum_decode
    import tiny_emit
    import transpose_fields
    for mod, names in ((tiny_emit, [n for n in dir(tiny_emit) if not n.startswith("trace_")]),
                       (transpose_fields, ["fit", "predict", "mismatches", "score"]),
                       (reducesum_decode, ["predict_main_offsets"])):
        for n in names:
            f = getattr(mod, n)
            if callable(f) and getattr(f, "__module__", None) == mod.__name__ and not isinstance(f, type):
                setattr(mod, n, wrap(mod.__name__, n, f))


@atexit.register
def dump():
    with open(os.path.join(OUT, "cases.json"), "w") as f:
        json.dump(cases, f, indent=0, sort_keys=True)
