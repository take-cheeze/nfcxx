"""Models whose data decides sizes in between (NonZero, NonMaxSuppression, a speech synthesizer's length): the heavy layers on
the NPU, the rest on the host by onnxruntime.

`split(model, samples)` runs the samples to see every tensor's shape, and cuts the model into parts that run one after the
other. A part for the NPU has convolutions and products and what lies between them; a dimension that differs between the samples
is padded (pad.py) up to a bound. A part that pad.py refuses, or that has too little to compute, stays on the host, and so does
a run whose sizes go beyond the bound.
"""
import json
import math
import os

import numpy as np
import onnx
from onnx import helper as h

import lower
import ov_ir
import pad

SEEDS = ("Conv", "ConvTranspose", "MatMul", "Gemm", "LSTM", "GRU", "ConvInteger", "MatMulInteger", "QLinearConv",
         "QLinearMatMul")
# Between two of the seeds. Not the arithmetic of positions and boxes behind them: fp16 has 11 bits.
BETWEEN = set(pad.RULES) - {"ArgMax", "ArgMin", "CumSum", "Equal", "Greater", "GreaterOrEqual", "Less", "LessOrEqual"} | {
    "Constant", "Dropout", "Einsum", "GroupNormalization", "DepthToSpace", "SpaceToDepth", "Upsample", "Sum"}
AFTER = {"BatchNormalization", "Relu", "LeakyRelu", "Sigmoid", "Softmax", "Tanh", "Clip", "HardSigmoid", "HardSwish", "Gelu",
         "Elu", "PRelu", "Dropout", "QuantizeLinear", "DequantizeLinear"}
RANDOM = set(ov_ir.RANDOM)
LEAST = 20e6  # multiplications worth a trip to the NPU


def session(model, plain=False):
    import onnxruntime as ort
    o = ort.SessionOptions()
    o.log_severity_level = 3
    o.add_session_config_entry("session.intra_op.allow_spinning", "0")  # threads that wait take power from the NPU
    if plain:
        o.graph_optimization_level = ort.GraphOptimizationLevel.ORT_DISABLE_ALL
    data = model if isinstance(model, str) else model.SerializeToString()
    return ort.InferenceSession(data, o, providers=["CPUExecutionProvider"])


def run(sess, values):
    names = [o.name for o in sess.get_outputs()]
    return dict(zip(names, sess.run(names, {i.name: values[i.name] for i in sess.get_inputs()})))


def seen(model, samples):
    """{tensor: (dtype, [its shape in each sample])}"""
    m = onnx.ModelProto.FromString(model.SerializeToString())
    have = {o.name for o in m.graph.output}
    m.graph.output.extend(onnx.ValueInfoProto(name=o) for n in m.graph.node for o in n.output if o and o not in have)
    sess, out = session(m, True), {}
    for x in samples:
        values = {**x, **run(sess, x)}
        for k, v in values.items():
            v = np.asarray(v)
            out.setdefault(k, (v.dtype, []))[1].append(tuple(v.shape))
    return out


def rows(model, shapes):
    """ScatterElements by an index that Expand repeats over whole rows, as PyTorch exports x[index] = y, as ScatterND, which
    copies rows. Returns how many there were."""
    g, count = model.graph, 0
    by = {o: n for n in g.node for o in n.output}
    for k, n in enumerate(list(g.node)):
        if n.op_type != "ScatterElements" or any(a.name == "reduction" for a in n.attribute):
            continue
        axis = next((a.i for a in n.attribute if a.name == "axis"), 0)
        e = by.get(n.input[1])
        while e is not None and e.op_type in ("Cast", "Identity"):
            e = by.get(e.input[0])
        if axis != 0 or e is None or e.op_type != "Expand" or e.input[0] not in shapes:
            continue
        # one index for a row, and whole rows, in every sample; ScatterND refuses other rows by itself
        if not all(math.prod(i) == i[0] == u[0] and len(i) == len(u) == len(d) and u[1:] == d[1:] for i, u, d in zip(
                *(shapes.get(t, (0, []))[1] for t in (e.input[0], n.input[2], n.input[0])))):
            continue
        name = n.output[0] + "/rows"
        g.initializer.append(onnx.numpy_helper.from_array(np.int64([-1, 1]), name + "/shape"))
        new = [h.make_node("Reshape", [e.input[0], name + "/shape"], [name + "/index"]),
               h.make_node("Cast", [name + "/index"], [name], to=onnx.TensorProto.INT64),
               h.make_node("ScatterND", [n.input[0], name, n.input[2]], [n.output[0]])]
        at = next(j for j, m in enumerate(g.node) if m.output and m.output[0] == n.output[0])
        del g.node[at]
        for j, m in enumerate(new):
            g.node.insert(at + j, m)
        count += 1
    if count:
        kept = lower.alive(g.node, {o.name for o in g.output})
        del g.node[:]
        g.node.extend(kept)
    return count


def work(n, shapes, weights):
    """The multiplications of a node, at the largest of the samples"""
    if n.op_type not in SEEDS:
        return 0
    out = max(math.prod(s) for s in shapes[next(o for o in n.output if o)][1])
    w = weights.get(n.input[1]) or shapes.get(n.input[1], (0, [(1,)]))[1][0]
    if n.op_type in ("Conv", "ConvInteger"):
        return out * math.prod(w[1:])
    if n.op_type == "ConvTranspose":
        return max(math.prod(s) for s in shapes[n.input[0]][1]) * math.prod(w[1:])
    if n.op_type in ("LSTM", "GRU"):
        return max(math.prod(s[:2]) for s in shapes[n.input[0]][1]) * math.prod(w)
    return out * max(s[-1] for s in shapes[n.input[0]][1])


class Cut:
    def __init__(self, model, samples, least=LEAST):
        model = onnx.ModelProto.FromString(model.SerializeToString())
        self.shapes = seen(model, samples)
        if rows(model, {**{i.name: (0, [tuple(i.dims)] * len(samples)) for i in model.graph.initializer}, **self.shapes}):
            self.shapes = seen(model, samples)
        self.model, self.g, self.least = model, model.graph, least
        self.weights = {i.name: tuple(i.dims) for i in self.g.initializer}
        self.nodes = list(self.g.node)
        self.by = {o: k for k, n in enumerate(self.nodes) for o in n.output if o}
        self.users = {}
        for k, n in enumerate(self.nodes):
            for i in lower.reads(n):
                self.users.setdefault(i, []).append(k)
        # what depends on shapes and constants alone: written into every part that reads it
        self.shapely = set()
        for k, n in enumerate(self.nodes):
            if n.op_type not in RANDOM and (n.op_type == "Shape" or all(
                    not i or i in self.weights or self.by.get(i) in self.shapely for i in lower.reads(n))):
                self.shapely.add(k)
        self.parts = self.divide()

    def sources(self, k):
        """The nodes whose results the node k needs, through the ones on shapes"""
        out, left, done = set(), [i for i in lower.reads(self.nodes[k])], set()
        while left:
            i = left.pop()
            p = self.by.get(i)
            if p is None or p in done:
                continue
            done.add(p)
            if p in self.shapely:
                left.extend(lower.reads(self.nodes[p]))
            else:
                out.add(p)
        return out

    def heavy(self, seeds):
        """Seeds, what lies on a way from one to another, and the activation behind the last"""
        able = [k in seeds or n.op_type in BETWEEN and not (  # slow on the NPU by positions that are computed
            n.op_type == "Gather" and n.input[1] not in self.weights and self.by.get(n.input[1]) not in self.shapely)
            for k, n in enumerate(self.nodes)]
        fwd, back = set(seeds), set(seeds)
        for k, n in enumerate(self.nodes):
            if k not in self.shapely and able[k] and (n.op_type not in SEEDS or k in seeds) and self.near[k] & fwd:
                fwd.add(k)
        users = {}
        for k, ps in self.near.items():
            for p in ps:
                users.setdefault(p, set()).add(k)
        for k in range(len(self.nodes) - 1, -1, -1):
            if k not in self.shapely and able[k] and (self.nodes[k].op_type not in SEEDS or k in seeds) and users.get(k, set()) & back:
                back.add(k)
        chosen = fwd & back
        for k, n in enumerate(self.nodes):
            if n.op_type in AFTER and k not in self.shapely and self.near[k] and self.near[k] <= chosen:
                chosen.add(k)
        return chosen

    def levels(self, chosen):
        """Even ones run on the host, odd ones on the NPU, each after those below it"""
        level = {}
        for k in range(len(self.nodes)):
            if k not in self.shapely:
                least = max((level[p] for p in self.near[k]), default=0)
                level[k] = least + ((least % 2 == 1) != (k in chosen))
        return level

    def components(self, nodes):
        nodes, out = set(nodes), []
        links = {k: set() for k in nodes}
        for k in nodes:
            for p in self.near[k] & nodes:
                links[k].add(p)
                links[p].add(k)
        while nodes:
            group, left = set(), [nodes.pop()]
            while left:
                k = left.pop()
                group.add(k)
                left.extend(links[k] - group)
            nodes -= group
            out.append(group)
        return out

    def divide(self):
        """[(on the NPU, nodes)] in the order they run"""
        self.near = {k: self.sources(k) for k in range(len(self.nodes)) if k not in self.shapely}
        self.macs = [work(n, self.shapes, self.weights) for n in self.nodes]
        seeds = {k for k, n in enumerate(self.nodes) if n.op_type in SEEDS and k not in self.shapely}
        while True:
            chosen = self.heavy(seeds)
            level, parts, small = self.levels(chosen), [], set()
            for v in range(max(level.values(), default=0) + 1):
                here = [k for k, u in level.items() if u == v]
                if v % 2 == 0:
                    if here:
                        parts.append((False, set(here)))
                    continue
                for group in self.components(here):
                    if sum(self.macs[k] for k in group) < self.least:
                        small |= group
                    parts.append((True, group))
            if not small & seeds:
                return parts
            seeds -= small

    def closed(self, group):
        """The group with the nodes on shapes that it reads, in order"""
        out, left = set(group), [i for k in group for i in lower.reads(self.nodes[k])]
        while left:
            p = self.by.get(left.pop())
            if p is not None and p not in out and p in self.shapely:
                out.add(p)
                left.extend(lower.reads(self.nodes[p]))
        return sorted(out)

    def extract(self, group, symbols=False):
        """The group as a model, of any size, or with `symbols` with the samples' sizes and a name for each that differs (the same for the
        same sizes)"""
        nodes = [self.nodes[k] for k in self.closed(group)]
        made = {o for n in nodes for o in n.output}
        reads = list(dict.fromkeys(i for n in nodes for i in lower.reads(n) if i and i not in made))
        final = {o.name for o in self.g.output}
        own = {o for k in group for o in self.nodes[k].output if o}
        outs = [o for k in sorted(group) for o in self.nodes[k].output if o and (
            o in final or any(u not in group for u in self.users.get(o, [])))]
        # nodes on shapes are copied, but a final output that is one has to come from somewhere
        names, inputs = {}, []
        for i in reads:
            if i in self.weights:
                continue
            dtype, shapes = self.shapes[i]
            dims = [None if not symbols else s[0] if len(set(s)) == 1 else names.setdefault(s, "d%d" % len(names))
                    for s in zip(*shapes)]
            inputs.append(h.make_tensor_value_info(i, h.np_dtype_to_tensor_dtype(dtype), dims))
        outputs = [h.make_tensor_value_info(o, h.np_dtype_to_tensor_dtype(self.shapes[o][0]), None) for o in outs if o in own]
        g = h.make_graph(nodes, "part", inputs, outputs, [i for i in self.g.initializer if i.name in set(reads)])
        m = h.make_model(g, opset_imports=self.model.opset_import, ir_version=min(max(self.model.ir_version, 4), 10))
        return m, {name: max(s) for s, name in names.items()}


def bound_of(n):
    """Room for a quarter more, in steps of an eighth of the power of two below"""
    n = math.ceil(n * 1.25)
    step = max(2 ** (n.bit_length() - 4), 1)
    return -(-n // step) * step


class Part:
    def __init__(self, model, padded=None, graph=None):
        self.model, self.padded, self.graph = model, padded, graph
        self.reads = [i.name for i in model.graph.input] if model is not None else []
        self._host, self.beyond = None, False

    @property
    def host(self):
        self._host = self._host or session(self.model)
        return self._host

    def __call__(self, values):
        if self.graph is not None:
            try:
                self.beyond = False
                return self.padded.run(self.graph, values)
            except ValueError:  # beyond the bound
                self.beyond = True
        return run(self.host, values)


class Split:
    """`parts` in the order they run; call it with {input: array}"""

    def __init__(self, parts, outputs):
        self.parts, self.outputs, self.spent = parts, outputs, None

    def __call__(self, inputs, clock=None):
        values = dict(inputs)
        for k, p in enumerate(self.parts):
            start = clock() if clock else 0
            values.update(p(values))
            if clock:
                self.spent = (self.spent or [0] * len(self.parts))
                self.spent[k] += clock() - start
        return {o: values[o] for o in self.outputs}

    def save(self, folder, blobs):
        os.makedirs(folder, exist_ok=True)
        for k, (p, blob) in enumerate(zip(self.parts, blobs)):
            onnx.save(p.model, os.path.join(folder, "%d.onnx" % k))
            if blob:
                with open(os.path.join(folder, "%d.blob" % k), "wb") as f:
                    f.write(blob)
                p.padded.dump(os.path.join(folder, "%d.blob.json" % k))
        with open(os.path.join(folder, "parts.json"), "w") as f:
            json.dump({"npu": [bool(b) for b in blobs], "outputs": self.outputs}, f)

    @staticmethod
    def load(folder, graph):
        """`graph(path)` loads a blob"""
        with open(os.path.join(folder, "parts.json")) as f:
            d = json.load(f)
        parts = []
        for k, npu in enumerate(d["npu"]):
            path = os.path.join(folder, "%d." % k)
            parts.append(Part(onnx.load(path + "onnx"), *([pad.Padded.load(path + "blob.json"), graph(path + "blob")] if npu else [])))
        return Split(parts, d["outputs"])


def split(model, samples, bounds={}, least=LEAST, log=print):
    """A `Split` whose NPU parts have `padded` but no graph yet. `bounds` {symbol as logged: its largest size}."""
    cut, parts, symbols = Cut(model, samples, least), [], {}
    for npu, group in cut.parts:
        m, sizes = cut.extract(group, npu)
        padded = None
        if npu:
            free, _ = cut.extract(group)  # of any size, for the host
            own = {}
            for s, n in sizes.items():
                own[s] = "n%d" % len(symbols)
                symbols[own[s]] = n
            for i in m.graph.input:
                for d in i.type.tensor_type.shape.dim:
                    if d.dim_param:
                        d.dim_param = own[d.dim_param]
            limits = {own[s]: bounds.get(own[s], bound_of(n)) for s, n in sizes.items()}
            what = "%d nodes, %.2f G multiplications" % (len(group), sum(cut.macs[k] for k in group) / 1e9)
            try:
                padded = pad.padded(m, limits)
                log("NPU: %s, from %s%s" % (what, cut.nodes[min(group)].output[0], "".join(
                    "; %s up to %d (seen %d)" % (k, v, symbols[k]) for k, v in limits.items())))
            except NotImplementedError as e:
                log("host: %s, for %s" % (what, e))
        parts.append(Part(free if npu else m, padded))
    return Split(parts, [o.name for o in model.graph.output])
