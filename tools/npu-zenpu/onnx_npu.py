#!/usr/bin/env python3
"""Any ONNX model on the Intel NPU: rewritten (optimize.py), quantized where that pays, compiled by the driver.

    python onnx_npu.py build MODEL.onnx OUT.blob                    # rewrites, and int8 weights if faster
    python onnx_npu.py build MODEL.onnx OUT.blob --data CALIB.npz   # and some activations in uint8, chosen on the device
    python onnx_npu.py check MODEL.onnx OUT.blob --data TEST.npz    # against onnxruntime
    python onnx_npu.py bench A.blob B.blob ...

A .npz holds an array for every input of the model by its name, with the samples stacked along a new first axis.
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
import optimize  # noqa: E402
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
    return ort.InferenceSession(model if isinstance(model, str) else model.SerializeToString(),
                                providers=["CPUExecutionProvider"])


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
    out = graph(x)
    return {k: out[k].reshape(v.shape).astype(np.float32) for k, v in reference.items()}


def error(graph, data, reference):
    """Root mean square of the outputs' error over that of the outputs' deviation from their mean; the worst output's."""
    e, s = {}, {}
    for x, ref in zip(data, reference):
        for k, y in outputs(graph, x, ref).items():
            e[k] = e.get(k, 0) + float(np.square(y - ref[k]).mean())
            s[k] = s.get(k, 0) + float(np.var(ref[k]))
    return max((e[k] / max(s[k], 1e-12)) ** 0.5 for k in e)


def cost(ms, err):
    """What a choice is judged by: 1 % more error has to buy more than 1 % of the time. By time alone the search takes groups
    that gain nothing measurable and lose several of 100 images."""
    return ms * (1 + err)


def search(g, data, reference, limit, log=lambda s: print(s, flush=True)):
    """The groups of layer inputs (optimize.groups) worth putting in uint8, timed on the device: each alone; together the
    ones that gained, best first, and all of a kind, which may gain where no single one does; then the best set again with
    one more or one less. Judged by `cost`, errors under `limit`. Returns (graph, keys, error)."""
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
    gain = sorted((cost(ms, err), k) for k, (ms, err) in zip(keys, alone) if ms < base[0] * 0.995 and err < limit)
    best, chosen = base, []
    prefixes = [[k for _, k in gain[:n]] for n in range(2, len(gain) + 1)]
    kinds = sorted({k[0] for k in keys})
    calm = [k for k, (ms, err) in zip(keys, alone) if err < limit]
    prefixes += [s for s in [[k for k in calm if k[0] == kind] for kind in kinds] + [calm] if len(s) > 1]
    tried = [([k], r) for k, r in zip(keys, alone)] + list(zip(prefixes, trial(prefixes) if prefixes else []))
    for s, r in tried:
        if cost(*r) < cost(*best) and r[1] < limit:
            best, chosen = r, s
    left = [k for k in keys if k not in chosen]
    sets = [chosen] + [chosen + [k] for k in left] + [[c for c in chosen if c != k] for k in chosen]
    again = trial(sets) if chosen else [base]
    c, k = min((cost(*r), i) for i, r in enumerate(again) if r[1] < limit or i == 0)
    if c < cost(*again[0]) * 0.99:
        best, chosen = again[k], sets[k]
    log("chosen: %s; %.2f ms, error %.3f" % ("; ".join(" ".join(k) for k in chosen) or "none", *best))
    return variant(chosen), chosen, best[1]


def forms_of(g):
    """What can be built without data: a model that comes quantized as it is or with fewer conversions, another with its
    weights in fp16 or int8."""
    if optimize.quantized(g):
        return {"as it is": g, "conversions at int8 operators": optimize.trim(g.copy()),
                "conversions at linear layers": optimize.trim(g.copy(), optimize.WEIGHTED)}
    return {"fp16": g, "int8 weights": optimize.int8_weights(g.copy())}


def fastest(forms, errors={}, log=lambda s: print(s, flush=True)):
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
    costs = {k: cost(v, errors.get(k, 0)) for k, v in ms.items()}
    return forms[next(k for k in costs if costs[k] <= 1.01 * min(costs.values()))]


def build(path, out, data=None, limit=0.1, weights=True):
    model = onnx.load(path)
    g = optimize.rewrite(model)
    if data and not optimize.quantized(g):
        calib = samples(data)
        sess = session(path)
        names = [o.name for o in sess.get_outputs()]
        reference = [dict(zip(names, sess.run(names, x))) for x in calib[:8]]
        best, chosen, err = search(g, calib, reference, limit)
        name = "int8 weights and %d groups in uint8" % len(chosen)
        g = fastest({"fp16": g, name: best}, {name: err})
    elif weights or optimize.quantized(g):
        g = fastest(forms_of(g))
    blob = blob_of(g)
    with open(out, "wb") as f:
        f.write(blob)
    print("%s: %.1f MB" % (out, len(blob) / 2 ** 20))


def load(path):
    with open(path, "rb") as f:
        return zenpu.default_device().graph(f.read())


def check(path, blobs, data):
    sess, data = session(path), samples(data)
    names = [o.name for o in sess.get_outputs()]
    reference = [dict(zip(names, sess.run(names, x))) for x in data]
    for b in blobs:
        g = load(b)
        same = sum(outputs(g, x, r)[names[0]].argmax() == r[names[0]].argmax() for x, r in zip(data, reference))
        print("%-28s error %.4f, the same largest value on %d of %d" % (os.path.basename(b), error(g, data, reference), same,
                                                                       len(data)))
        g.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("model")
    p.add_argument("out")
    p.add_argument("--data", help="calibration samples (.npz)")
    p.add_argument("--error", type=float, default=0.1, help="the largest error of the outputs, relative to their spread")
    p.add_argument("--fp16", action="store_true", help="only the rewrites")
    p = sub.add_parser("check")
    p.add_argument("model")
    p.add_argument("blobs", nargs="+")
    p.add_argument("--data", required=True)
    p = sub.add_parser("compile", help="a model as it is, without rewrites")
    p.add_argument("model")
    p.add_argument("out")
    p = sub.add_parser("bench")
    p.add_argument("blobs", nargs="+")
    a = ap.parse_args()
    if a.cmd == "build":
        if a.fp16 and a.data:
            ap.error("--fp16 takes no --data")
        build(a.model, a.out, a.data, a.error, not a.fp16)
    elif a.cmd == "compile":
        blob = zenpu.compile_onnx(a.model).native()
        with open(a.out, "wb") as f:
            f.write(blob)
    elif a.cmd == "check":
        check(a.model, a.blobs, a.data)
    else:
        for b, ms in zip(a.blobs, times([load(b) for b in a.blobs], 8, 20)):
            print("%-28s %.2f ms" % (os.path.basename(b), ms))


if __name__ == "__main__":
    main()
