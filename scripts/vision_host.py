#!/usr/bin/env python3
"""Models of image filters (scripts/vision_onnx.py, scripts/vision_cv.py) as native code for this machine, without a runtime.

    vision_host.py MODEL.onnx -o kernel.c        the C program (docs/notes/uop-host-image.md)
    vision_host.py MODEL.onnx -o kernel.so       compiled for this machine

    run = vision_host.load(model, threads=4)     from Python: images in, images out, arrays of shape [H, W] or [H, W, 3]
"""
import argparse
import copy
import ctypes
import functools
import os
import subprocess
import sys
import tempfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
FLAGS = ["-O3", "-march=native", "-mprefer-vector-width=512", "-fopenmp"]
# What float32 needs to be ONNX's: no product and sum in one step. The others change no result, and let gcc make vectors:
# host_image.rb refuses floats that may be infinite and a division by what may be 0, so there are no NaNs, and the sign of a zero
# cannot reach a pixel. Said to gcc, fminf and fmaxf are one operation; as branches they keep it from making vectors
FLOATS = ["-ffp-contract=off", "-fno-math-errno", "-fno-trapping-math", "-fno-signed-zeros", "-ffinite-math-only"]
EXACT = ["-ffp-contract=off", "-fno-math-errno", "-fno-trapping-math"]


# gcc takes no gathers for Intel's processors before Sapphire Rapids, whose microcode against Downfall made them slow. The loops that read computed places
# (rotate, deband, nlmeans) are slower still one pixel at a time: `rotate` took 23 ms with single loads and 7 with gathers on such a processor
GATHERS = "-mtune-ctrl=use_gather_2parts,use_gather_4parts,use_gather_8parts"


@functools.lru_cache
def gathers(cc):
    """[GATHERS] where the compiler knows the option (gcc's, for x86)."""
    if os.uname().machine != "x86_64":
        return []
    got = subprocess.run([cc, GATHERS, "-x", "c", "-", "-S", "-o", os.devnull], input="int x;", text=True, capture_output=True)
    return [] if got.returncode or got.stderr else [GATHERS]


def _floats(value):
    return value.type.tensor_type.elem_type == 1  # TensorProto.FLOAT


def render(model):
    """The C program for a model of standard operators, or ValueError with what is not supported."""
    # float frames (scripts/vision_ffmpeg_float.py) have a generator of their own
    script = "host_float.rb" if any(_floats(v) for v in model.graph.input) else "host_image.rb"
    with tempfile.NamedTemporaryFile(suffix=".onnx") as f:
        f.write(model.SerializeToString())
        f.flush()
        got = subprocess.run([os.environ.get("RUBY", "ruby"), os.path.join(HERE, "uopgen/targets", script), f.name],
                             capture_output=True, text=True)
    if got.returncode:
        raise ValueError(got.stderr.strip())
    # what vision_ffmpeg.py says of the frames, and if there are several, of which ones they are
    return got.stdout + "".join(f'\nconst char image_{p.key}[] = "{p.value}";\n' for p in model.metadata_props if p.key in ("video", "window"))


def build(source, out, flags=None):
    flags = FLAGS if flags is None else flags
    if os.uname().machine not in ("x86_64", "i686"):
        flags = [f for f in flags if not f.startswith("-mprefer")]
    cc = os.environ.get("CC", "cc")
    if "-march=native" in flags:
        flags = [*flags, *gathers(cc)]
    # float frames may hold NaNs, infinities and negative zeros, which the others of FLOATS say there are not
    floats = EXACT if source.startswith("// float image") else FLOATS
    subprocess.run([cc, "-std=gnu11", *flags, *floats, "-shared", "-fPIC", "-x", "c", "-", "-o", out],
                   input=source, text=True, check=True)


class load:  # noqa: N801
    """A model that is called with its images and answers its output, or a tuple if there are more."""

    def __init__(self, model, threads=None, flags=None):
        self.plan = None
        self.source = render(model)
        def turned(node, perm):
            return node.op_type == "Transpose" and any(list(a.ints) == perm for a in node.attribute if a.name == "perm")

        # one row of colours, [1, 1, W, C], has the shape of a plane of C columns: the nodes about it say which it is
        colours = {n.input[0] for n in model.graph.node if turned(n, [0, 3, 1, 2])}
        colours |= {n.output[0] for n in model.graph.node if turned(n, [0, 2, 3, 1])}

        def size(v):  # [1, 1, H, W] is an image of one channel, [1, H, W, C] of C
            d = tuple(d.dim_value for d in v.type.tensor_type.shape.dim)
            return d[2:] if d[1] == 1 and not (v.name in colours and d[3] in (3, 4)) else d[1:]
        const = {t.name for t in model.graph.initializer}
        self.dtype = np.float32 if any(_floats(v) for v in model.graph.input) else np.uint8
        self.inputs = [size(v) for v in model.graph.input if v.name not in const]
        self.outputs = [size(v) for v in model.graph.output]
        with tempfile.TemporaryDirectory() as d:
            build(self.source, os.path.join(d, "kernel.so"), flags)
            self.lib = ctypes.CDLL(os.path.join(d, "kernel.so"))
        self.lib.image_new.restype = ctypes.c_void_p
        self.lib.image_free.argtypes = [ctypes.c_void_p]
        self.lib.image_run.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
        self.plan = self.lib.image_new(threads or os.cpu_count())
        if not self.plan:
            raise MemoryError("image_new")

    def twin(self, threads=1):
        """The same code with memory of its own, to run at the same time as this one."""
        t = copy.copy(self)
        t.plan = self.lib.image_new(threads)
        if not t.plan:
            raise MemoryError("image_new")
        return t

    def __call__(self, *images, out=None):
        if [i.shape for i in images] != self.inputs or any(i.dtype != self.dtype for i in images):
            raise ValueError(f"the model takes {self.dtype.__name__} images of the sizes {self.inputs}")
        images = [np.ascontiguousarray(i) for i in images]
        outs = [np.empty(s, self.dtype) for s in self.outputs] if out is None else out
        if [(o.shape, o.dtype, o.flags.c_contiguous) for o in outs] != [(s, self.dtype, True) for s in self.outputs]:
            raise ValueError(f"the results are contiguous {self.dtype.__name__} images of the sizes {self.outputs}")
        self.lib.image_run(self.plan, (ctypes.c_void_p * len(images))(*(i.ctypes.data for i in images)),
                           (ctypes.c_void_p * len(outs))(*(o.ctypes.data for o in outs)))
        return outs[0] if len(outs) == 1 else tuple(outs)

    def __del__(self):
        if self.plan:
            self.lib.image_free(self.plan)


def main():
    import onnx
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("model")
    ap.add_argument("-o", required=True)
    a = ap.parse_args()
    try:
        source = render(onnx.load(a.model))
    except ValueError as e:
        sys.exit(str(e))
    if a.o.endswith(".so"):
        build(source, a.o)
    else:
        with open(a.o, "w") as f:
            f.write(source)


if __name__ == "__main__":
    main()
