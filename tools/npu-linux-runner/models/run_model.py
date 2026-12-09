"""Run an ONNX model on the Intel NPU as a sequence of OpenVINO-compiled segments, and check it against onnxruntime.

The graph is cut into segments, each segment is extracted as a sub-model and compiled to one NPU blob, and one
inference walks the segments in order (one device call per segment). The cut policy sets the granularity:

  op      one segment per node; a Relu that is the only consumer of a Conv or Add is fused into it.
          Flatten, Reshape and Identity run on the host as views.
  block   cut where a residual block ends: after an Add and the Relu (or, in a QDQ model, the QuantizeLinear and
          DequantizeLinear) that follows it; --group N puts N blocks in a segment.
  whole   the whole graph as one segment.

Transfer modes:
  copy    every call returns a host array, and the next call takes a host array (the simple path).
  chain   a segment's output tensor is bound directly as the next segment's input tensor (no host copy).

Usage:
  python run_model.py MODEL.onnx --cut block --group 1 [--mode chain] [--precision FP16] [--repeat 20] [--profile]
                      [--streams N [--async]] [--batch N [--unroll]]
"""
import argparse
import os
import sys
import time

import numpy as np
import onnx
from onnx import shape_inference
from onnx.utils import Extractor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ovnpu  # noqa: E402

HOST_VIEWS = ("Flatten", "Reshape", "Identity")


class Segment:
    def __init__(self, name, inputs, outputs, host_node=None):
        self.name, self.inputs, self.outputs, self.host_node = name, inputs, outputs, host_node
        self.cm = self.req = None
        self.in_index = self.out_index = None


def _consumers(graph):
    cons = {}
    for n in graph.node:
        for i in n.input:
            cons.setdefault(i, []).append(n)
    return cons


def cuts_op(model):
    """One segment per node, with a sole-consumer Relu fused into its Conv or Add producer."""
    g = model.graph
    inits = {i.name for i in g.initializer}
    cons = _consumers(g)
    fused = set()
    segs = []
    for n in g.node:
        if n.name in fused:
            continue
        ins = [i for i in n.input if i and i not in inits]
        outs = list(n.output)
        if n.op_type in ("Conv", "Add", "Gemm") and len(cons.get(n.output[0], [])) == 1 \
                and cons[n.output[0]][0].op_type == "Relu":
            r = cons[n.output[0]][0]
            fused.add(r.name)
            outs = list(r.output)
        name = "%s%s" % (n.name or n.op_type, "+relu" if outs != list(n.output) else "")
        segs.append(Segment(name, ins, outs, n if n.op_type in HOST_VIEWS else None))
    return segs


def cuts_block(model, group):
    """Linear segments cut at residual-block ends, `group` blocks each, then the tail."""
    g = model.graph
    cons = _consumers(g)
    cuts = []
    for n in g.node:
        if n.op_type != "Add":
            continue
        # A block ends after the Add's Relu; a QDQ model folds the Relu into QuantizeLinear -> DequantizeLinear.
        t, tail = n.output[0], []
        while len(cons.get(t, [])) == 1 and cons[t][0].op_type in ("Relu", "QuantizeLinear", "DequantizeLinear"):
            tail.append(cons[t][0].op_type)
            t = cons[t][0].output[0]
        if tail and tail[0] in ("Relu", "QuantizeLinear"):
            cuts.append(t)
    if not cuts:
        raise SystemExit("no residual blocks (Add then Relu or Q/DQ) in this model: use --cut op or whole")
    bounds = [g.input[0].name] + cuts[group - 1::group]
    if bounds[-1] != cuts[-1]:
        bounds.append(cuts[-1])
    segs = [Segment("seg%02d" % i, [bounds[i]], [bounds[i + 1]]) for i in range(len(bounds) - 1)]
    segs.append(Segment("tail", [bounds[-1]], [o.name for o in g.output]))
    return segs


def build(model, cut, group, precision):
    inf = shape_inference.infer_shapes(model)
    if cut == "op":
        segs = cuts_op(model)
    elif cut == "block":
        segs = cuts_block(model, group)
    else:
        segs = [Segment("whole", [i.name for i in model.graph.input], [o.name for o in model.graph.output])]
    ex = Extractor(inf)
    for i, s in enumerate(segs):
        if s.host_node is not None:
            continue
        sub = ex.extract_model(s.inputs, s.outputs)
        cm = ovnpu.load(ovnpu.compile_blob(sub, precision, tag="%s_%03d" % (cut, i)))
        s.cm, s.req = cm, cm.create_infer_request()
        names = [p.get_any_name() for p in cm.inputs]
        s.in_index = [names.index(n) if n in names else k for k, n in enumerate(s.inputs)]
        names = [p.get_any_name() for p in cm.outputs]
        s.out_index = [names.index(n) if n in names else k for k, n in enumerate(s.outputs)]
    return segs


def clone(segs):
    """The same segments with their own infer requests, for running another image concurrently."""
    out = []
    for s in segs:
        c = Segment(s.name, s.inputs, s.outputs, s.host_node)
        c.cm, c.in_index, c.out_index = s.cm, s.in_index, s.out_index
        c.req = s.cm.create_infer_request() if s.cm is not None else None
        out.append(c)
    return out


def throughput(segs, streams, n, feeds, outputs, mode, dtype):
    """Run n inferences on each of `streams` lanes at once (one thread per lane). Returns (images/s, lane outputs)."""
    from concurrent.futures import ThreadPoolExecutor
    lanes = [segs] + [clone(segs) for _ in range(streams - 1)]
    for lane in lanes:
        run(lane, feeds, outputs, mode, dtype)

    def work(lane):
        for _ in range(n):
            res = run(lane, feeds, outputs, mode, dtype)
        return res[0]
    t = time.perf_counter()
    with ThreadPoolExecutor(streams) as ex:
        res = list(ex.map(work, lanes))
    return streams * n / (time.perf_counter() - t), res


def throughput_async(segs, streams, n, feeds, outputs, dtype):
    """Like throughput(), but event-driven: no thread per lane. Each segment's completion callback binds its output
    tensor to the next segment's input and starts it, and the last segment's callback starts the lane's next image.
    So segment k of one image runs while segment k+1 of another runs, with no host thread waiting on a device call.
    Segments must be device segments (no host views); --cut block and whole qualify. Returns (images/s, outputs)."""
    import threading
    import openvino as ov
    if any(s.host_node is not None for s in segs):
        raise SystemExit("--async needs device-only segments: use --cut block or whole")
    lanes = [segs] + [clone(segs) for _ in range(streams - 1)]
    x = {k: ov.Tensor(np.ascontiguousarray(v, dtype), shared_memory=True) for k, v in feeds.items()}
    done = threading.Event()
    lock = threading.Lock()
    left = [streams]
    res = [None] * streams
    err = []

    def start(lane, li, k, count):
        s = lane[k]
        for j, name in enumerate(s.inputs):
            if k == 0:
                t = x[name]
            else:
                p = lane[k - 1]
                t = p.req.get_output_tensor(p.out_index[p.outputs.index(name)])
            s.req.set_input_tensor(s.in_index[j], t)

        def cb(_userdata, k=k, count=count):
            try:
                if k + 1 < len(lane):
                    start(lane, li, k + 1, count)
                elif count + 1 < n:
                    start(lane, li, 0, count + 1)
                else:
                    last = lane[-1]
                    res[li] = [np.array(last.req.get_output_tensor(last.out_index[last.outputs.index(o)]).data,
                                        np.float32) for o in outputs]
                    with lock:
                        left[0] -= 1
                        if left[0] == 0:
                            done.set()
            except Exception as e:  # surfaced after the wait
                err.append(e)
                done.set()
        s.req.set_callback(cb, None)
        s.req.start_async()

    for lane in lanes:  # warm up synchronously
        run(lane, feeds, outputs, "chain", dtype)
    t = time.perf_counter()
    for li, lane in enumerate(lanes):
        start(lane, li, 0, 0)
    done.wait()
    dt = time.perf_counter() - t
    for lane in lanes:
        for s in lane:
            s.req.wait()
    if err:
        raise err[0]
    return streams * n / dt, [r[0] for r in res]


def _host_view(node, x):
    if node.op_type == "Flatten":
        axis = next((a.i for a in node.attribute if a.name == "axis"), 1)
        return x.reshape(int(np.prod(x.shape[:axis])), -1)
    if node.op_type == "Identity":
        return x
    raise RuntimeError("host view %s needs a constant shape; not supported" % node.op_type)


def run(segs, feeds, outputs, mode, dtype, times=None):
    """One inference. feeds: graph input name -> array. Returns the named outputs as float32 arrays."""
    import openvino as ov
    env = {k: np.ascontiguousarray(v, dtype) for k, v in feeds.items()}
    for s in segs:
        t0 = time.perf_counter()
        if s.host_node is not None:
            x = env[s.inputs[0]]
            x = x.data if isinstance(x, ov.Tensor) else x
            env[s.outputs[0]] = np.ascontiguousarray(_host_view(s.host_node, np.asarray(x)))
        elif mode == "chain":
            for k, name in enumerate(s.inputs):
                v = env[name]
                s.req.set_input_tensor(s.in_index[k], v if isinstance(v, ov.Tensor) else ov.Tensor(v, shared_memory=True))
            s.req.infer()
            for k, name in enumerate(s.outputs):
                env[name] = s.req.get_output_tensor(s.out_index[k])
        else:
            res = s.req.infer({s.in_index[k]: env[n] for k, n in enumerate(s.inputs)})
            vals = list(res.values())
            for k, name in enumerate(s.outputs):
                env[name] = np.asarray(vals[s.out_index[k]])
        if times is not None:
            times.setdefault(s.name, []).append(time.perf_counter() - t0)
    return [np.array(env[k].data if isinstance(env[k], ov.Tensor) else env[k], np.float32) for k in outputs]


def set_batch(model, n):
    """The model with batch n: dim 0 of every graph input and output set to n, and the stored shapes of intermediates
    dropped (they are inferred again). For graphs whose batch is fixed only at the boundary, such as ResNet50 with
    Flatten; a Reshape with a constant batch of 1 inside the graph would still need its shape changed."""
    for v in list(model.graph.input) + list(model.graph.output):
        v.type.tensor_type.shape.dim[0].dim_value = n
    del model.graph.value_info[:]
    for node in model.graph.node:
        if node.op_type == "Reshape":
            raise SystemExit("--batch: the graph has a Reshape (node %s); its target shape is not rewritten" % node.name)
    return model


def unroll_batch(model, n):
    """The model with batch n as n independent batch-1 copies of the graph in one model: Split on axis 0, every node
    copied per image with renamed tensors, the weights shared, and the copies' outputs joined with Concat. One device
    call still runs the whole batch, but the compiler sees no batch dimension inside the graph (see README: the NPU
    compiler's own batch handling gives wrong results for images 1..n-1 at batch 2 to 8)."""
    import onnx
    from onnx import helper
    g = model.graph
    inits = {i.name for i in g.initializer}
    inp, out = g.input[0], g.output[0]
    nodes = [helper.make_node("Split", [inp.name, "unroll_split_sizes"], ["%s__img%d" % (inp.name, k) for k in range(n)],
                              axis=0)]
    sizes = onnx.numpy_helper.from_array(np.ones(n, np.int64), "unroll_split_sizes")
    for k in range(n):
        ren = lambda t: t if (not t or t in inits) else "%s__img%d" % (t, k)  # noqa: E731
        for node in g.node:
            c = onnx.NodeProto()
            c.CopyFrom(node)
            c.name = "%s__img%d" % (node.name, k)
            c.input[:] = [ren(t) for t in node.input]
            c.output[:] = [ren(t) for t in node.output]
            nodes.append(c)
    nodes.append(helper.make_node("Concat", ["%s__img%d" % (out.name, k) for k in range(n)], [out.name], axis=0))
    del g.node[:]
    g.node.extend(nodes)
    g.initializer.append(sizes)
    for v in (inp, out):
        v.type.tensor_type.shape.dim[0].dim_value = n
    del g.value_info[:]
    return model


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("model")
    ap.add_argument("--cut", choices=("op", "block", "whole"), default="block")
    ap.add_argument("--group", type=int, default=1, help="residual blocks per segment (--cut block)")
    ap.add_argument("--mode", choices=("copy", "chain"), default="copy")
    ap.add_argument("--precision", choices=("FP16", "FP32"), default="FP16", help="segment IO precision")
    ap.add_argument("--repeat", type=int, default=20)
    ap.add_argument("--profile", action="store_true", help="print the slowest segments")
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--streams", type=int, default=0, help="also measure throughput with N images in flight")
    ap.add_argument("--async", dest="use_async", action="store_true",
                    help="drive the --streams lanes with completion callbacks instead of one thread per lane")
    ap.add_argument("--batch", type=int, default=1, help="images per inference (rewrites the model's batch dimension)")
    ap.add_argument("--unroll", action="store_true",
                    help="with --batch: n batch-1 copies of the graph in one model instead of a batch dimension")
    args = ap.parse_args()

    import onnxruntime as ort
    model = onnx.load(args.model)
    if args.batch > 1:
        model = unroll_batch(model, args.batch) if args.unroll else set_batch(model, args.batch)
    t = time.time()
    segs = build(model, args.cut, args.group, args.precision)
    t_build = time.time() - t
    dtype = np.float16 if args.precision == "FP16" else np.float32
    inp = model.graph.input[0]
    shape = [d.dim_value or 1 for d in inp.type.tensor_type.shape.dim]
    x = np.random.default_rng(args.seed).standard_normal(shape, dtype=np.float32)
    out_name = model.graph.output[0].name
    src = args.model if args.batch == 1 else model.SerializeToString()
    ref = ort.InferenceSession(src, providers=["CPUExecutionProvider"]).run([out_name], {inp.name: x})[0]
    got = run(segs, {inp.name: x}, [out_name], args.mode, dtype)[0].reshape(ref.shape)
    # Top-1 per image of the batch.
    top_got, top_ref = got.reshape(args.batch, -1).argmax(1), ref.reshape(args.batch, -1).argmax(1)
    top_ok = bool((top_got == top_ref).all())
    ts, per = [], {}
    for _ in range(args.repeat):
        t = time.perf_counter()
        run(segs, {inp.name: x}, [out_name], args.mode, dtype, per if args.profile else None)
        ts.append(time.perf_counter() - t)
    calls = sum(1 for s in segs if s.req is not None)
    diff = float(np.abs(got - ref).max())
    print("cut=%s%s mode=%s io=%s batch=%d | device calls %d | build %.1fs | median %.2f ms, min %.2f ms "
          "(%.2f ms per image) | max diff %.4g (ref max %.3g) | top-1 %s vs %s %s" % (
              args.cut, " group=%d" % args.group if args.cut == "block" else "", args.mode, args.precision, args.batch,
              calls, t_build, 1e3 * float(np.median(ts)), 1e3 * min(ts), 1e3 * float(np.median(ts)) / args.batch, diff,
              float(np.abs(ref).max()), ",".join(map(str, top_got[:8])), ",".join(map(str, top_ref[:8])),
              "PASS" if top_ok else "FAIL"), flush=True)
    ok = top_ok
    if args.streams:
        if args.use_async:
            ips, outs = throughput_async(segs, args.streams, args.repeat, {inp.name: x}, [out_name], dtype)
        else:
            ips, outs = throughput(segs, args.streams, args.repeat, {inp.name: x}, [out_name], args.mode, dtype)
        lanes_ok = all(np.array_equal(o.reshape(got.shape), got) for o in outs)
        ok = ok and lanes_ok
        ips *= args.batch  # the lanes count inferences; each is a batch
        print("streams=%d%s | %.1f images/s (%.2f ms per image) | lane outputs equal the single run: %s" % (
            args.streams, " async" if args.use_async else "", ips, 1e3 / ips, lanes_ok), flush=True)
    if args.profile:
        rows = sorted(((float(np.median(v)), k) for k, v in per.items()), reverse=True)
        total = sum(r[0] for r in rows)
        print("per-segment median sum %.2f ms; slowest:" % (1e3 * total))
        for med, k in rows[:10]:
            print("  %8.3f ms  %s" % (1e3 * med, k))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
