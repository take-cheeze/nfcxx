#!/usr/bin/env python3
"""Any ONNX model on the Intel NPU: rewritten (optimize.py), quantized where that pays, compiled by the driver.

    python onnx_npu.py build MODEL.onnx OUT.blob                    # rewrites, and int8 weights if faster
    python onnx_npu.py build MODEL.onnx OUT.blob --data CALIB.npz   # and some activations in uint8, chosen on the device
    python onnx_npu.py check MODEL.onnx OUT.blob --data TEST.npz    # against onnxruntime
    python onnx_npu.py bench A.blob B.blob ...
    python onnx_npu.py split MODEL.onnx FOLDER --data A.npz B.npz ...   # when the data decides sizes: the heavy parts
    python onnx_npu.py check MODEL.onnx FOLDER --data C.npz ...         # on the NPU, the rest on the host (split.py)

`--set sequence=128` gives a symbolic dimension its size (1 otherwise), `--set rate=16000` an input a fixed value, and
`--set input=1x512` an input its shape.

`--pad sequence=128` takes every size up to 128, by padding (pad.py), and `--pad height=640:32` the multiples of 32;
`--set input=1x3xheightxwidth` names the dimensions of a file that has none. `pad.Padded.load("OUT.blob.json").run(graph,
arrays)` pads and crops.

A .npz holds an array for every input of the model by its name, with the samples stacked along a new first axis. With `--pad`
they come at the full size, and an array under the dimension's name has the size of each sample. For `split` each file is one
run, its arrays as the model takes them; dimensions that differ between the files are padded.
"""
import argparse
import copy
import os
import subprocess
import sys
import tempfile
import time

import numpy as np
import onnx

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lower  # noqa: E402
import optimize  # noqa: E402
import pad  # noqa: E402
import split  # noqa: E402
import zenpu  # noqa: E402


def samples(path, limit=None):
    """[{input: array}] of a .npz"""
    with np.load(path) as z:
        data = {k: z[k] for k in z.files}
    n = min(len(v) for v in data.values())
    return [{k: v[i] for k, v in data.items()} for i in range(n)[:limit]]


def session(model):
    import onnxruntime as ort
    ort.set_default_logger_severity(3)
    if isinstance(model, str) and next(o.version for o in onnx.load(model, load_external_data=False).opset_import
                                       if o.domain in ("", "ai.onnx")) < 7:  # onnxruntime does not run these
        model = lower.current(onnx.load(model))
    return ort.InferenceSession(model if isinstance(model, str) else model.SerializeToString(),
                                providers=["CPUExecutionProvider"])


def references(path, data, dims=None, limit=None, padded=None):
    """(names of the outputs, `data` without the inputs that `dims` fixes, what onnxruntime gives for the first `limit`).
    For a `padded` model it runs at each sample's own size; the data then is what its graph takes, the references have NaN
    in the padding."""
    dims = dims or {}
    given = {k: v for k, v in dims.items() if isinstance(v, (list, tuple))}
    sess = session(pad.named(lower.current(onnx.load(path), 7), given) if given else path)
    names = [o.name for o in sess.get_outputs()]
    kinds = {"tensor(int64)": np.int64, "tensor(int32)": np.int32, "tensor(bool)": np.bool_}
    fixed = {i.name: np.full([d if isinstance(d, int) else 1 for d in i.shape], dims[i.name], kinds.get(i.type, np.float32))
             for i in sess.get_inputs() if isinstance((dims or {}).get(i.name), int)}
    if padded:
        data = [padded.natural(x) for x in data]
    reference = [dict(zip(names, sess.run(names, {**x, **fixed}))) for x in data[:limit]]
    if padded:
        reference = [{k: padded.spread(k, v, padded.at(x)) for k, v in y.items()} for x, y in zip(data, reference)]
        data = [padded.feed(x) for x in data]
    return names, [{k: v for k, v in x.items() if k not in fixed} for x in data], reference


def ranges(g, tensors, data, percentile=99.99):
    """{tensor: (low, high)} over `data`: the widest of the samples' percentiles."""
    m = copy.deepcopy(g.model)
    have = {o.name for o in m.graph.output}
    m.graph.output.extend(onnx.helper.make_tensor_value_info(t, 1, None) for t in tensors if t not in have)
    sess, out = session(m), {t: (np.inf, -np.inf) for t in tensors}
    for x in data:
        for t, y in zip(tensors, sess.run(tensors, x)):
            y = y.reshape(-1)
            y = y[::max(1, y.size >> 17) | 1]  # an odd step visits every row and column
            lo, hi = np.percentile(y, [100 - percentile, percentile])
            out[t] = (min(out[t][0], float(lo)), max(out[t][1], float(hi)))
    return out


def noise(g, count=2):
    """Samples for a model that came without any."""
    rng, out = np.random.default_rng(0), []
    for _ in range(count):
        x = {}
        for i in g.g.input:
            shape, t = g.shapes[i.name], onnx.helper.tensor_dtype_to_np_dtype(g.types[i.name])
            x[i.name] = rng.normal(size=shape).astype(t) if t.kind == "f" else np.ones(shape, t)
        out.append(x)
    return out


def scales(data=None):
    """For optimize.rewrite: the scale of each tensor that gets squared, by its largest value in `data`; by noise without
    data, with more room left."""
    def by_peak(g, tensors):
        found = ranges(g, tensors, data[:8] if data else noise(g), 100)
        return {t: optimize.scale_of(max(-lo, hi), 100 if data else 32) for t, (lo, hi) in found.items()}
    return by_peak


def shifts(g, q, data):
    """{output of a layer that `q` quantizes: the mean drift of each channel} over `data`"""
    model, found = optimize.drift(g, q)
    if not found:
        return {}
    sess = session(model)
    runs = [sess.run(list(found.values()), x) for x in data]
    return {k: np.mean(v, 0) for k, v in zip(found, zip(*runs))}


class CompileError(Exception):
    pass


def blob_of(g):
    """The compiled blob, from a process of its own: the driver's compiler aborts on some graphs, taking its process along."""
    with tempfile.TemporaryDirectory() as d:
        model, out = os.path.join(d, "model.onnx"), os.path.join(d, "out.blob")
        onnx.save(g.model, model)
        p = subprocess.run([sys.executable, os.path.abspath(__file__), "compile", model, out], capture_output=True, text=True)
        if p.returncode:
            lines = p.stderr.strip().splitlines() or [""]
            raise CompileError("the compiler died with signal %d" % -p.returncode if p.returncode < 0 else lines[-1][:300])
        with open(out, "rb") as f:
            return f.read()


def compiled(g):
    blob = blob_of(g)
    return zenpu.default_device().graph(blob)


def times(graphs, rounds=5, runs=12):
    """The median ms of each, in alternating rounds: right after a compile a run can take twice its time."""
    ms = [[] for _ in graphs]
    for r in range(rounds + 1):
        for g, out in zip(graphs, ms):
            g.run()
            for _ in range(runs):
                t = time.perf_counter()
                g.run()
                if r:
                    out.append((time.perf_counter() - t) * 1e3)
    return [float(np.median(v)) for v in ms]


def outputs(graph, x, reference):
    """A blob's outputs in the shapes of `reference` {name: array}."""
    out = graph({k: v for k, v in x.items() if k in graph.inputs})
    return {k: out[k].reshape(v.shape).astype(np.float32) for k, v in reference.items()}


def error(graph, data, reference):
    """Root mean square of the outputs' error over that of the outputs' deviation from their mean, over the samples for an
    output of one value; the worst output's."""
    e, s = {}, {}
    for x, ref in zip(data, reference):
        for k, y in outputs(graph, x, ref).items():
            e[k] = e.get(k, 0) + float(np.nanmean(np.square(y - ref[k])))
            s[k] = s.get(k, 0) + float(np.nanvar(ref[k]))
    s.update((k, len(reference) * float(np.var([r[k] for r in reference]))) for k, v in reference[0].items() if v.size == 1)
    return max((e[k] / max(s[k], 1e-12)) ** 0.5 for k in e)


LIMIT, ROUNDS = 0.1, 4


def cost(ms, err, limit=LIMIT):
    """What a choice is judged by: 1 % more error has to buy more than 1 % of the time, or less for a wider `limit`. By time
    alone the search takes groups that gain nothing measurable and lose several of 100 images."""
    return ms * (1 + err * LIMIT / limit)


def search(g, data, reference, limit, log=lambda s: print(s, flush=True)):
    """The groups of layer inputs (optimize.groups) worth putting in uint8, timed on the device: each alone; together the
    ones that gained, best first, and all of a kind, which may gain where no single one does; then the best set again with
    one more or one less, until that gains nothing. Judged by `cost`, errors under `limit`. Returns (graph, keys, error)."""
    found = optimize.groups(g)
    limits = ranges(g, [t for ts in found.values() for t in ts], data)

    def quantize(keys):
        v = optimize.uint8_inputs(g.copy(), limits, keys) if keys else g.copy()
        return optimize.int8_weights(v)

    weights, both = shifts(g, quantize([]), data), shifts(g, quantize(list(found)), data)

    def variant(keys):
        """Quantized, with the biases corrected for it: a layer's drift depends on whether its own input is in uint8."""
        inputs = {t for k in keys for t in found[k]}
        chosen = {n.output[0]: both if n.input[0] in inputs else weights for n in g.nodes if optimize.weighted(g, n)}
        return optimize.rebias(quantize(keys), {k: v[k] for k, v in chosen.items() if k in v})

    def trial(sets):
        """[(ms, error)] of the sets of keys; infinite for one that does not compile"""
        graphs = []
        for s in sets:
            try:
                graphs.append(compiled(variant(s)))
            except CompileError as e:
                log("%s: does not compile: %s" % ("; ".join(" ".join(k) for k in s) or "int8 weights", e))
                graphs.append(None)
        good = [b for b in graphs if b is not None]
        res = iter(list(zip(times(good), [error(b, data[:8], reference[:8]) for b in good])))
        for b in good:
            b.close()
        return [(np.inf, np.inf) if b is None else next(res) for b in graphs]

    keys = sorted(found, key=str)
    base, *alone = trial([[]] + [[k] for k in keys])
    log("%-56s %6.2f ms  error %.3f" % ("int8 weights", *base))
    for k, (ms, err) in zip(keys, alone):
        log("%-56s %+6.2f ms  error %.3f" % ("+ %s after %s, %s (%d)" % (*k, len(found[k])), ms - base[0], err))
    gain = sorted((cost(ms, err, limit), k) for k, (ms, err) in zip(keys, alone) if ms < base[0] * 0.995 and err < limit)
    best, chosen = base, []
    prefixes = [[k for _, k in gain[:n]] for n in range(2, len(gain) + 1)]
    kinds = sorted({k[0] for k in keys})
    calm = [k for k, (ms, err) in zip(keys, alone) if err < limit]
    prefixes += [s for s in [[k for k in calm if k[0] == kind] for kind in kinds] + [calm] if len(s) > 1]
    tried = [([k], r) for k, r in zip(keys, alone)] + list(zip(prefixes, trial(prefixes) if prefixes else []))
    for s, r in tried:
        if cost(*r, limit) < cost(*best, limit) and r[1] < limit:
            best, chosen = r, s
    worth = list(keys)  # to add or drop: after a round only what gained by itself
    for _ in range(ROUNDS if chosen else 0):
        sets = [chosen] + [[c for c in chosen if c != k] if k in chosen else chosen + [k] for k in worth]
        again = trial(sets)
        costs = [cost(*r, limit) if r[1] < limit or not i else np.inf for i, r in enumerate(again)]
        k = int(np.argmin(costs))
        if costs[k] >= costs[0] * 0.99:
            break
        best, chosen = again[k], sets[k]
        worth = [w for i, w in enumerate(worth, 1) if i != k and costs[i] < costs[0]]
    log("chosen: %s; %.2f ms, error %.3f" % ("; ".join(" ".join(k) for k in chosen) or "none", *best))
    return variant(chosen), chosen, best[1]


def forms_of(g):
    """What can be built without data: a model that comes quantized as it is or with fewer conversions, another with its
    weights in fp16 or int8."""
    if optimize.quantized(g):
        return {"as it is": g, "conversions at int8 operators": optimize.trim(g.copy()),
                "conversions at linear layers": optimize.trim(g.copy(), optimize.WEIGHTED)}
    return {"fp16": g, "int8 weights": optimize.int8_weights(g.copy())}


def fastest(forms, errors={}, limit=LIMIT, log=lambda s: print(s, flush=True)):
    """The form of the least time, or `cost` where `errors` has its error; the first of those within 1 %."""
    done = {}
    for name, v in forms.items():
        try:
            done[name] = compiled(v)
        except CompileError as e:
            log("%s: does not compile: %s" % (name, e))
    if not done:
        raise SystemExit("no form compiles")
    ms = dict(zip(done, times(list(done.values()))))
    for name, v in ms.items():
        log("%-40s %.2f ms" % (name, v))
    costs = {k: cost(v, errors.get(k, 0), limit) for k, v in ms.items()}
    return forms[next(k for k in costs if costs[k] <= 1.01 * min(costs.values()))]


def build(path, out, data=None, limit=LIMIT, weights=True, dims=None, bounds=None):
    model, padded = onnx.load(path), None
    if bounds:
        padded = pad.padded(model, bounds, dims)
        model = padded.model
    if data:
        _, calib, reference = references(path, samples(data), dims, 8, padded)
    g = optimize.rewrite(model, dims=None if padded else dims, scales=scales(calib if data else None))
    if data and not optimize.quantized(g):
        best, chosen, err = search(g, calib, reference, limit)
        name = "int8 weights and %d groups in uint8" % len(chosen)
        g = fastest({"fp16": g, name: best}, {name: err}, limit)
    elif weights or optimize.quantized(g):
        g = fastest(forms_of(g))
    blob = blob_of(g)
    with open(out, "wb") as f:
        f.write(blob)
    if padded:
        padded.dump(out + ".json")
    print("%s: %.1f MB" % (out, len(blob) / 2 ** 20))


def load(path):
    with open(path, "rb") as f:
        return zenpu.default_device().graph(f.read())


def check(path, blobs, data, dims=None):
    raw = samples(data)
    for b in blobs:
        g = load(b)
        padded = pad.Padded.load(b + ".json") if os.path.exists(b + ".json") else None
        names, data, reference = references(path, raw, dims, None, padded)
        same = sum(np.where(np.isnan(r[names[0]]), -np.inf, outputs(g, x, r)[names[0]]).argmax() == np.nanargmax(r[names[0]])
                   for x, r in zip(data, reference))
        print("%-28s error %.4f, the same largest value on %d of %d" % (os.path.basename(b), error(g, data, reference), same,
                                                                       len(data)))
        g.close()


def runs(paths):
    """[{input: array}] of files that hold one run each"""
    out = []
    for p in paths:
        with np.load(p) as z:
            out.append({k: z[k] for k in z.files})
    return out


def build_split(path, folder, files, limit=LIMIT, bounds=None):
    data = runs(files)
    whole = split.split(onnx.load(path), data, bounds or {})
    blobs = [None] * len(whole.parts)
    fed = {k: ([], []) for k, p in enumerate(whole.parts) if p.padded}
    for x in data:
        values = dict(x)
        for k, p in enumerate(whole.parts):
            y = p(values)
            if k in fed:
                at = p.padded.at(values)
                fed[k][0].append(p.padded.feed(values))
                fed[k][1].append({n: p.padded.spread(n, v, at) for n, v in y.items()})
            values.update(y)
    for k, (calib, reference) in fed.items():
        g = optimize.rewrite(whole.parts[k].padded.model, scales=scales(calib))
        forms, errors = forms_of(g), {}
        for name in list(forms):
            try:
                b = compiled(forms[name])
            except CompileError as e:
                print("part %d, %s: does not compile: %s" % (k, name, e), flush=True)
                del forms[name]
                continue
            errors[name] = error(b, calib, reference)
            print("part %d, %s: error %.4f" % (k, name, errors[name]), flush=True)
            b.close()
        forms = {n: f for n, f in forms.items() if errors[n] < limit}
        if forms:
            blobs[k] = blob_of(fastest(forms, errors, limit))
        else:
            print("part %d stays on the host" % k)
    whole.save(folder, blobs)


def check_split(path, folder, files):
    """Each output against onnxruntime's, and the time on both"""
    own, whole = split.session(path), split.Split.load(folder, load)
    here = there = 0
    for k, (f, x) in enumerate(zip(files, runs(files))):
        whole(x)  # the first run of a shape allocates
        want = split.run(own, x)
        whole.spent = None
        t = [time.perf_counter()]
        got = whole(x, time.perf_counter)
        t.append(time.perf_counter())
        split.run(own, x)
        t.append(time.perf_counter())
        here, there = here + t[1] - t[0], there + t[2] - t[1]
        print("%s: %.1f ms (%s), onnxruntime %.1f ms" % (os.path.basename(f), 1e3 * (t[1] - t[0]), " ".join(
            "%s %.1f" % ("NPU" if p.graph and not p.beyond else "host", 1e3 * s) for p, s in zip(whole.parts, whole.spent)),
            1e3 * (t[2] - t[1])))
        for n, w in want.items():
            if got[n].shape != w.shape:
                print("    %s: %s, not %s" % (n, got[n].shape, w.shape))
            elif w.size:
                d = got[n].astype(np.float64) - w
                print("    %s %s: error %.4f, at most %.3g" % (n, w.shape, np.sqrt(np.square(d).mean() / max(np.square(
                    w.astype(np.float64)).mean(), 1e-12)), np.abs(d).max()))
    print("%.1f ms, onnxruntime %.1f ms" % (here * 1e3 / len(files), there * 1e3 / len(files)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("model")
    p.add_argument("out")
    p.add_argument("--data", help="calibration samples (.npz)")
    p.add_argument("--error", type=float, default=LIMIT, help="the largest error of the outputs, relative to their spread")
    p.add_argument("--fp16", action="store_true", help="only the rewrites")
    p.add_argument("--set", action="append", default=[], metavar="NAME=N")
    p.add_argument("--pad", action="append", default=[], metavar="NAME=N[:STEP]")
    p = sub.add_parser("check")
    p.add_argument("model")
    p.add_argument("blobs", nargs="+")
    p.add_argument("--data", required=True, nargs="+")
    p.add_argument("--set", action="append", default=[], metavar="NAME=N")
    p = sub.add_parser("split")
    p.add_argument("model")
    p.add_argument("out")
    p.add_argument("--data", required=True, nargs="+")
    p.add_argument("--error", type=float, default=LIMIT)
    p.add_argument("--bound", action="append", default=[], metavar="n0=N")
    p = sub.add_parser("compile", help="a model as it is, without rewrites")
    p.add_argument("model")
    p.add_argument("out")
    p = sub.add_parser("bench")
    p.add_argument("blobs", nargs="+")
    a = ap.parse_args()
    dims = {k: [int(d) if d.isdigit() else d for d in v.split("x")] if "x" in v else int(v)
            for k, v in (x.split("=") for x in getattr(a, "set", []))}
    bounds = {k: tuple(map(int, (v + ":1").split(":")[:2])) for k, v in (x.split("=") for x in getattr(a, "pad", []))}
    if a.cmd == "build":
        if a.fp16 and a.data:
            ap.error("--fp16 takes no --data")
        build(a.model, a.out, a.data, a.error, not a.fp16, dims, bounds)
    elif a.cmd == "compile":
        blob = zenpu.compile_onnx(a.model).native()
        with open(a.out, "wb") as f:
            f.write(blob)
    elif a.cmd == "split":
        build_split(a.model, a.out, a.data, a.error, {k: int(v) for k, v in (x.split("=") for x in a.bound)})
    elif a.cmd == "check" and os.path.isdir(a.blobs[0]):
        check_split(a.model, a.blobs[0], a.data)
    elif a.cmd == "check":
        check(a.model, a.blobs, a.data[0], dims)
    else:
        for b, ms in zip(a.blobs, times([load(b) for b in a.blobs], 8, 20)):
            print("%-28s %.2f ms" % (os.path.basename(b), ms))


if __name__ == "__main__":
    main()
