"""RoiAlign on the host by roialign.c, some five times as fast as onnxruntime's.

`hosted(model, session)` runs a model by onnxruntime sessions with its RoiAligns in C between them, or by one session if there is
no RoiAlign that the C code can do or no C compiler ($CC, cc). NPU_HOST_C=0 turns the C code off.
"""
import ctypes
import functools
import hashlib
import os
import platform
import subprocess
import tempfile

import numpy as np
import onnx
from onnx import helper as h

import lower

HERE = os.path.dirname(os.path.abspath(__file__))
FLAGS = ["-O3", "-march=native", "-fno-math-errno", "-fopenmp", "-shared", "-fPIC", "-std=c11"]


@functools.lru_cache(None)
def library():
    """The compiled roialign.c, kept in ~/.cache for this processor; None if it cannot be built"""
    if os.environ.get("NPU_HOST_C") == "0":
        return None
    source, compiler = os.path.join(HERE, "roialign.c"), os.environ.get("CC", "cc")
    try:
        with open("/proc/cpuinfo") as f:  # -march=native: not for another machine with the same home
            cpu = next((line for line in f if line.startswith("flags")), "")
    except OSError:
        cpu = platform.processor()
    try:
        with open(source, "rb") as f:
            key = hashlib.sha256(f.read() + repr((compiler, FLAGS, platform.machine(), cpu)).encode()).hexdigest()[:16]
        folder = os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"), "npu-zenpu")
        path = os.path.join(folder, "roialign-%s.so" % key)
        if not os.path.exists(path):
            os.makedirs(folder, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=folder) as tmp:
                made = os.path.join(tmp, "roialign.so")
                subprocess.run([compiler, *FLAGS, "-o", made, source], check=True, capture_output=True)
                os.replace(made, path)
        f = ctypes.CDLL(path).roi_align
    except (OSError, subprocess.CalledProcessError):
        return None
    f.restype = ctypes.c_int
    return f


class Unfit(ValueError):
    """Boxes left to onnxruntime"""


def attributes(n, opset):
    a = {i.name: h.get_attribute_value(i) for i in n.attribute}
    mode = a.get("coordinate_transformation_mode", b"half_pixel" if opset >= 16 else b"output_half_pixel")
    return dict(size=(a.get("output_height", 1), a.get("output_width", 1)), samples=a.get("sampling_ratio", 0),
                scale=a.get("spatial_scale", 1.0), half_pixel=mode == b"half_pixel", average=a.get("mode", b"avg") == b"avg")


def align(x, boxes, index, size, samples, scale=1.0, half_pixel=False, average=True):
    """`x` [N, C, H, W], `boxes` [B, 4], `index` [B]: [B, C, *size], float32"""
    x = np.ascontiguousarray(x, np.float32)
    boxes = np.ascontiguousarray(np.asarray(boxes, np.float32) * np.float32(scale))
    index = np.ascontiguousarray(index, np.int64)
    n = len(boxes)
    if not average or samples < 1 or x.ndim != 4 or boxes.shape != (n, 4) or index.shape != (n,):
        raise Unfit("RoiAlign: not for the C code")
    if n and (index.min() < 0 or index.max() >= len(x)) or not np.isfinite(boxes).all():
        raise Unfit("RoiAlign: box or index out of range")
    out = np.empty((n, x.shape[1], *size), np.float32)
    if out.size:
        threads = min(4, len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else os.cpu_count() or 1)
        ptr = [a.ctypes.data_as(ctypes.c_void_p) for a in (x, boxes, index, out)]
        if library()(ptr[0], *x.shape, ptr[1], ptr[2], n, *size, samples, int(half_pixel), ptr[3], threads):
            raise MemoryError("RoiAlign")
    return out


def run(sess, values):
    names = [o.name for o in sess.get_outputs()]
    return dict(zip(names, sess.run(names, {i.name: values[i.name] for i in sess.get_inputs()})))


class Cut:
    """What does not need a RoiAlign's result | the RoiAligns | the rest. A RoiAlign behind another stays in the rest."""

    def __init__(self, model, session):
        g = model.graph
        opset = next(o.version for o in model.opset_import if o.domain in ("", "ai.onnx"))
        late, before, self.rois, after = set(), [], [], []
        for n in g.node:
            if late & set(lower.reads(n)):
                after.append(n)
                late |= set(n.output)
                continue
            a = attributes(n, opset) if n.op_type == "RoiAlign" else None
            if a and a["average"] and a["samples"] > 0 and float32(model, n.input[0]):
                self.rois.append((n, a))
                late |= set(n.output)
            else:
                before.append(n)
        if not self.rois:
            raise NotImplementedError("no RoiAlign for the C code")
        self.constants = {}
        weights = {i.name: i for i in g.initializer}
        for n, _ in self.rois:
            self.constants.update({i: onnx.numpy_helper.to_array(weights[i]) for i in n.input if i in weights})
        final = [o.name for o in g.output]
        needed = set(final) | {i for n in after for i in lower.reads(n)} | {i for n, _ in self.rois for i in n.input}
        early = [o for n in before for o in n.output if o in needed]
        made = {o for n in after for o in n.output}
        types = {i.name: i.type.tensor_type.elem_type for i in known(model)}
        types.update({n.output[0]: onnx.TensorProto.FLOAT for n, _ in self.rois})
        reads = [i for i in dict.fromkeys(i for n in after for i in lower.reads(n)) if i and i not in made and i not in weights]
        if any(not types.get(i) for i in reads):
            raise NotImplementedError("a tensor's type is not known")

        def part(nodes, inputs, outputs):
            if not outputs:
                return None
            read = {i for n in nodes for i in lower.reads(n)} | set(outputs)
            return session(h.make_model(h.make_graph(
                nodes, "part", [i for i in inputs if i.name in read], [onnx.ValueInfoProto(name=o) for o in outputs],
                [i for i in g.initializer if i.name in read]), opset_imports=model.opset_import, ir_version=model.ir_version))

        self.before = part(before, [i for i in g.input if i.name not in weights], early)
        self.after = part(after, [h.make_tensor_value_info(i, types[i], None) for i in reads], [o for o in final if o in made])
        self.final = final

    def __call__(self, values):
        values = {**self.constants, **values}
        if self.before:
            values.update(run(self.before, values))
        for n, a in self.rois:
            values[n.output[0]] = align(*(values[i] for i in n.input), **a)
        if self.after:
            values.update(run(self.after, values))
        return {o: values[o] for o in self.final}


def known(model):
    g = onnx.shape_inference.infer_shapes(model).graph
    return [*g.value_info, *g.input, *g.output]


def float32(model, name):
    return any(i.name == name and i.type.tensor_type.elem_type == onnx.TensorProto.FLOAT for i in known(model))


def hosted(model, session):
    """A function from {input: array} to {output: array}"""
    if any(n.op_type == "RoiAlign" for n in model.graph.node) and library():
        try:
            cut = Cut(model, session)
        except NotImplementedError:
            pass
        else:
            whole = functools.lru_cache(None)(lambda: session(model))

            def either(values):
                try:
                    return cut(values)
                except Unfit:
                    return run(whole(), values)
            return either
    sess = session(model)
    return lambda values: run(sess, values)
