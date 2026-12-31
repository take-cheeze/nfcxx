#!/usr/bin/env python3
"""ONNX Runtime and OpenCV for the Ruby tests (peer.rb): the references they compare with, which Ruby has no bindings of here.

One request a line on stdin, one answer a line on stdout, both JSON. An array is {"dtype": NumPy's name, "shape": [...],
"path": a file of its bytes}.
    {"op": "run", "model": PATH, "feeds": {name: array}, "dir": DIR, "library": PATH or null, "threads": N}
        -> {"outputs": [array, ...]}
    {"op": "cv", "fn": "cvtColor", "args": [...], "kwargs": {...}, "dir": DIR}  -> {"outputs": [array or number, ...]}
        (an argument that is an array is read; a string "cv2.X" is that constant)
    {"op": "have", "module": "cv2"}  -> {"have": true or false}
    {"op": "time_run", ...as run, "n": times}  -> {"outputs": [...], "ms": the median of n runs}
    {"op": "cvprog", "inputs": [array], "steps": [[fn, args, kwargs]], "outputs": [ref], "n": times, "threads": N, "dir": DIR}
        -> {"outputs": [...], "ms": the median of n runs of all steps, or null if n is 0}
        A ref is {"ref": i, "pick": j or null}: the i-th of the inputs followed by the steps' results (the j-th of a tuple).
    {"op": "video", "kind": "video" or "telecined", "shapes": [a plane's shape, ...], "n": N, "seed": S, "repeats": bool, "dir": DIR}
        -> {"outputs": [array, ...]}  (one for each plane, [N, *shape]; the frames of frames.py, by NumPy's generator)
A failure is {"error": text}. No model or OpenCV function is judged here: the comparison is the test's.
"""
import functools
import importlib.util
import json
import sys
import tempfile
import time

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


def median_ms(f, n):
    out = []
    for _ in range(n):
        t = time.perf_counter()
        f()
        out.append(time.perf_counter() - t)
    return float(np.median(out)) * 1e3


def program(q):
    import cv2
    if q.get("threads"):
        cv2.setNumThreads(q["threads"])
    inputs = [load(a) for a in q["inputs"]]
    fixed = {}  # the arrays among the steps' arguments are read once, not in the time measured

    def read(a):
        if isinstance(a, dict) and "path" in a:
            if a["path"] not in fixed:
                fixed[a["path"]] = load(a)
            return fixed[a["path"]]
        return argument(a) if not isinstance(a, (list, dict)) else a

    def prepare(a):
        if isinstance(a, dict) and "ref" in a:
            return a
        if isinstance(a, list):
            return tuple(prepare(x) for x in a)
        return read(a)

    steps = [(getattr(cv2, fn), [prepare(a) for a in args], {k: prepare(v) for k, v in kwargs.items()}) for fn, args, kwargs in q["steps"]]

    def value(a, values):
        if isinstance(a, dict):
            v = values[a["ref"]]
            return v if a.get("pick") is None else v[a["pick"]]
        if isinstance(a, tuple):
            return tuple(value(x, values) for x in a)
        return a

    def go():
        values = list(inputs)
        for f, args, kwargs in steps:
            values.append(f(*[value(a, values) for a in args], **{k: value(v, values) for k, v in kwargs.items()}))
        return [value(r, values) for r in q["outputs"]]

    got = go()
    ms = median_ms(go, q["n"]) if q.get("n") else None
    return {"outputs": [save(x, q["dir"]) for x in got], "ms": ms}


def repeats(frames, seed):
    """The same video with frames that are there twice or more, and ones that differ by little from the one before."""
    r = np.random.default_rng(seed)
    out = []
    for f in frames:
        out.append(f)
        while r.random() < .5:
            out.append([np.clip(p + (r.integers(0, 40, p.shape) == 0) * r.integers(-9, 10, p.shape), 0, 255).astype(np.uint8) for p in out[-1]] if r.random() < .6 else out[-1])
    return out[:len(frames)]


def telecined(shapes, n, seed):
    """Frames of which the fields are of two times of a picture that moves, three and two in turn, with a little noise."""
    r = np.random.default_rng(seed)
    pictures = [r.integers(0, 4, (s[0], s[1] // 3 + 1) if len(s) == 2 else s).repeat(3, 1)[:, :s[1]] * 60 + 30 for s in shapes]
    at = lambda k: [np.clip(np.roll(p, 5 * k, 1) + r.integers(-2, 3, p.shape), 0, 255).astype(np.uint8) for p in pictures]
    moments = [at(k) for k in range(n + 2)]
    out = []
    for i in range(n):
        a, b = divmod(i, 5)
        top, bottom = [(0, 0), (1, 1), (1, 2), (2, 3), (3, 3)][b]
        out.append([np.where(np.arange(p.shape[0])[:, None] % 2 == 0, p, q) for p, q in zip(moments[4 * a + top], moments[4 * a + bottom])])
    return out


def video(shapes, n, seed):
    """Frames with noise, still parts and parts that move or change by little, so that the filters take all their ways."""
    r = np.random.default_rng(seed)
    out = []
    base = [r.integers(0, 256, s, dtype=np.int64) for s in shapes]
    soft = [np.cumsum(r.integers(-6, 7, s), axis=1) + 128 for s in shapes]
    for i in range(n):
        planes = []
        for b, s in zip(base, soft):
            p = np.where(np.arange(s.shape[0]).reshape((-1,) + (1,) * (s.ndim - 1)) % 16 < 8, np.roll(s, i, axis=1), b)
            p = p + r.integers(-1, 2, p.shape) * r.integers(0, (1, 4, 13)[i % 3] + 1, p.shape)
            planes.append(np.clip(p, 0, 255).astype(np.uint8))
        out.append(planes)
    return out


def answer(q):
    if q["op"] == "have":
        return {"have": importlib.util.find_spec(q["module"]) is not None}
    if q["op"] == "video":
        shapes = [tuple(s) for s in q["shapes"]]
        frames = {"video": video, "telecined": telecined}[q["kind"]](shapes, q["n"], q["seed"])
        if q.get("repeats"):
            frames = repeats(frames, q["seed"])
        return {"outputs": [save(np.stack([f[p] for f in frames]), q["dir"]) for p in range(len(shapes))]}
    if q["op"] in ("run", "time_run"):
        s = session(q["model"], q.get("library"), q.get("threads", 0))
        feeds = {k: load(v) for k, v in q["feeds"].items()}
        said = {"outputs": [save(x, q["dir"]) for x in s.run(None, feeds)]}
        if q["op"] == "time_run":
            said["ms"] = median_ms(lambda: s.run(None, feeds), q["n"]) if q["n"] else None
        return said
    if q["op"] == "cvprog":
        return program(q)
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
