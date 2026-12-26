#!/usr/bin/env python3
"""Models of image filters (scripts/vision_onnx.py, scripts/vision_cv.py) as native code for this machine, without a runtime.

    vision_host.py MODEL.onnx -o kernel.c        the C program (docs/notes/uop-host-image.md)
    vision_host.py MODEL.onnx -o kernel.so       compiled for this machine

    run = vision_host.load(model, threads=4)     from Python: images in, images out, arrays of shape [H, W] or [H, W, 3]
"""
import argparse
import copy
import ctypes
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


def render(model):
    """The C program for a model of standard operators, or ValueError with what is not supported."""
    with tempfile.NamedTemporaryFile(suffix=".onnx") as f:
        f.write(model.SerializeToString())
        f.flush()
        got = subprocess.run([os.environ.get("RUBY", "ruby"), os.path.join(HERE, "uopgen/targets/host_image.rb"), f.name],
                             capture_output=True, text=True)
    if got.returncode:
        raise ValueError(got.stderr.strip())
    # what vision_ffmpeg.py says of the frames, and if there are several, of which ones they are
    return got.stdout + "".join(f'\nconst char image_{p.key}[] = "{p.value}";\n' for p in model.metadata_props if p.key in ("video", "window"))


def build(source, out, flags=None):
    flags = FLAGS if flags is None else flags
    if os.uname().machine not in ("x86_64", "i686"):
        flags = [f for f in flags if not f.startswith("-mprefer")]
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", *flags, *FLOATS, "-shared", "-fPIC", "-x", "c", "-", "-o", out],
                   input=source, text=True, check=True)


class load:  # noqa: N801
    """A model that is called with its images and answers its output, or a tuple if there are more."""

    def __init__(self, model, threads=None, flags=None):
        self.plan = None
        self.source = render(model)
        def size(v):  # [1, 1, H, W] is an image of one channel, [1, H, W, 3] of three
            d = tuple(d.dim_value for d in v.type.tensor_type.shape.dim)
            return d[2:] if d[1] == 1 else d[1:]
        const = {t.name for t in model.graph.initializer}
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
        if [i.shape for i in images] != self.inputs or any(i.dtype != np.uint8 for i in images):
            raise ValueError(f"the model takes uint8 images of the sizes {self.inputs}")
        images = [np.ascontiguousarray(i) for i in images]
        outs = [np.empty(s, np.uint8) for s in self.outputs] if out is None else out
        if [(o.shape, o.dtype, o.flags.c_contiguous) for o in outs] != [(s, np.uint8, True) for s in self.outputs]:
            raise ValueError(f"the results are contiguous uint8 images of the sizes {self.outputs}")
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
