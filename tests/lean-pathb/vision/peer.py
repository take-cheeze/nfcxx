#!/usr/bin/env python3
"""ONNX Runtime and OpenCV for the Ruby tests (peer.rb): the references they compare with, which Ruby has no bindings of here.

One request a line on stdin, one answer a line on stdout, both JSON. An array is {"dtype": NumPy's name, "shape": [...],
"path": a file of its bytes}.
    {"op": "run", "model": PATH, "feeds": {name: array}, "dir": DIR, "library": PATH or null, "threads": N}
        -> {"outputs": [array, ...]}
    {"op": "cv", "fn": "cvtColor", "args": [...], "kwargs": {...}, "dir": DIR}  -> {"outputs": [array or number, ...]}
        (an argument that is an array is read; a string "cv2.X" is that constant)
    {"op": "have", "module": "cv2"}  -> {"have": true or false}
A failure is {"error": text}. No model or OpenCV function is judged here: the comparison is the test's.
"""
import functools
import importlib.util
import json
import sys
import tempfile

import numpy as np


def load(a):
    return np.fromfile(a["path"], dtype=a["dtype"]).reshape(a["shape"])


def save(x, directory):
    x = np.ascontiguousarray(x)
    with tempfile.NamedTemporaryFile(dir=directory, delete=False) as f:
        x.tofile(f)
    return {"dtype": x.dtype.name, "shape": list(x.shape), "path": f.name}


@functools.lru_cache(maxsize=64)
def session(model, library, threads):
    import onnxruntime as ort
    options = ort.SessionOptions()
    options.log_severity_level = 3
    if threads:
        options.intra_op_num_threads = threads
    if library:
        options.register_custom_ops_library(library)
    return ort.InferenceSession(model, options, providers=["CPUExecutionProvider"])


def argument(a):
    if isinstance(a, dict) and "path" in a:
        return load(a)
    if isinstance(a, str) and a.startswith("cv2."):
        import cv2
        return getattr(cv2, a[4:])
    if isinstance(a, list):
        return tuple(argument(x) for x in a)
    return a


def answer(q):
    if q["op"] == "have":
        return {"have": importlib.util.find_spec(q["module"]) is not None}
    if q["op"] == "run":
        s = session(q["model"], q.get("library"), q.get("threads", 0))
        got = s.run(None, {k: load(v) for k, v in q["feeds"].items()})
        return {"outputs": [save(x, q["dir"]) for x in got]}
    import cv2
    got = getattr(cv2, q["fn"])(*[argument(a) for a in q.get("args", [])], **{k: argument(v) for k, v in q.get("kwargs", {}).items()})
    got = got if isinstance(got, tuple) else (got,)
    return {"outputs": [save(x, q["dir"]) if isinstance(x, np.ndarray) else x for x in got]}


for line in sys.stdin:
    try:
        said = answer(json.loads(line))
    except Exception as e:  # noqa: BLE001 - the test says what failed
        said = {"error": f"{type(e).__name__}: {e}"}
    print(json.dumps(said), flush=True)
