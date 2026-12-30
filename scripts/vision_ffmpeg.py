#!/usr/bin/env python3
"""The filters of an ffmpeg command as an ONNX model.

    vision_ffmpeg.py -o OUT.onnx 'ffmpeg -s 1920x1080 -pix_fmt yuv420p -f rawvideo -i in.yuv -vf "hflip,crop=960:540" out.yuv'
    vision_ffmpeg.py -o OUT.onnx --size 1920x1080 'ffmpeg -i in.mp4 -vf "format=gray,lut=val*0.8,dilation" out.mp4'
        -o OUT.so       compiled for this machine (scripts/vision_host.py; tools/vision-gst runs it in GStreamer)
        --custom        nodes of the domain nfcxx.ffmpeg, with their definitions; else ai.onnx operators only
        --like FFMPEG   `convolution` and `huesaturation` as this program has them, for builds differ (default: the source of 6.1.1)

The model has an input and an output of [1, 1, H, W] for each plane: x and y for gray, else x0, x1, x2 and y0, y1, y2 in
ffmpeg's order (Y U V; G B R), and x3 for alpha; rgb24 and bgr24 frames are one image [1, H, W, 3], and rgba, bgra, argb, abgr and
bgr0 frames one of [1, H, W, 4]. It takes the frames as they are decoded,
in the format that the command names, or if it names none in the first `format` of the filters. -filter_complex may have several
branches of the one input ("split[a][b];[b]negate[c];[a][c]hstack"). scripts/vision_run.py runs the whole command, files too.

`scale`, a `format` that converts, and the output's -s and -pix_fmt are nfcxx.ffmpeg::scale, with -sws_flags. A frame that
a decoder marks as of the full range, or of another matrix than BT.601, needs in_range and in_color_matrix in `scale`: the
command does not show such marks. What would make other pixels than the model is refused, by name: filters and options that
are not known here, an expression that depends on time.

What a filter over time makes of a frame is a function of the frames around it. Those are inputs of their own, x0@-1 for the
plane x0 of the frame before, and a filter that makes several frames of one has outputs like y0@1. The model's property
`window` says which frames of a video they are, see Window. Two such filters in a row, a limit that depends on the time (fade)
and filters that go on from what they made before (hqdn3d) are refused.
"""
import argparse
import copy
import fractions
import functools
import hashlib
import itertools
import json
import math
import re
import shlex
import subprocess
import sys
import typing

import numpy as np
from onnx import TensorProto, helper, numpy_helper

import vision_ffmpeg_filters
import vision_ffmpeg_float
import vision_ffmpeg_moving
import vision_ffmpeg_sources
import vision_ffmpeg_counts
import vision_ffmpeg_key
import vision_ffmpeg_measure
import vision_ffmpeg_time
import vision_ffmpeg_denoise
import vision_ffmpeg_freq
import vision_ffmpeg_spatial
import vision_ffmpeg_warp
import vision_filters_content
import vision_onnx
import vision_swscale
from vision_ffmpeg_filters import Results
from vision_ffmpeg_text import Expression, link, number, options, switch

vision_ffmpeg_filters.FILTERS.update(vision_ffmpeg_time.FILTERS | vision_ffmpeg_key.FILTERS | vision_ffmpeg_warp.FILTERS | vision_ffmpeg_denoise.FILTERS | vision_ffmpeg_spatial.FILTERS | vision_ffmpeg_counts.FILTERS
                                   | vision_ffmpeg_measure.FILTERS | vision_ffmpeg_freq.FILTERS)

# name: (the planes' log2 shrink of width and height, component of each plane in `lut`, limited range)
FORMATS = {"gray": ([(0, 0)], "c", False), "gbrp": ([(0, 0)] * 3, "gbr", False),
           "yuv420p": ([(0, 0), (1, 1), (1, 1)], "yuv", True), "yuv422p": ([(0, 0), (1, 0), (1, 0)], "yuv", True),
           "yuv444p": ([(0, 0)] * 3, "yuv", True), "yuv440p": ([(0, 0), (0, 1), (0, 1)], "yuv", True),
           "rgb24": ([(0, 0)] * 3, "rgb", False), "bgr24": ([(0, 0)] * 3, "bgr", False)}
# With alpha (a), or a byte that says nothing (x)
FORMATS |= {name: ([(0, 0)] * 4, comps, False) for name, comps in vision_ffmpeg_filters.RGBA.items()}
FORMATS |= {f"yuva{n}p": ([*FORMATS[f"yuv{n}p"][0], (0, 0)], "yuva", True) for n in (420, 422, 444)}
# Planes of float32, G B R: only scripts/vision_ffmpeg_float.py reads them
FORMATS["gbrpf32le"] = ([(0, 0)] * 3, "gbr", False)
RGB = tuple(f for f in FORMATS if "r" in FORMATS[f][1])
PACKED = tuple(f for f in RGB if f not in ("gbrp", "gbrap", *vision_ffmpeg_float.FORMATS))
# The maps of remap: its one plane here has the two bytes of each pixel, the low one first, so it is twice as wide
FORMATS["gray16le"] = ([(0, 0)], "w", False)
FORMATS["gray8"] = FORMATS["gray"]
ALIAS = {"gray8": "gray", "gray16": "gray16le"}
NUMBER = "n"  # the model's input that has the number of a frame
STATE = "s"  # s0, s1, ...: inputs that have what a run on the frame before made as s0_new, s1_new, ...
STOCK = ("ffmpeg", False, False, False, False, False)  # what probe() says of the source of 6.1.1

# --- The filters. Each one adds to the planes' lists of vision_onnx filters.

class Frame:
    """What the filters so far make of a frame: `nodes` that end in the planes `names`, then `lines` for each plane.

    full, matrix: the marks of the frame: the range (None: not marked), and the matrix by its name in vision_swscale. like: that
    of probe(). The frames of one graph, which `split` makes, have the same `nodes`. window: which frames of the video it is made
    of. field: "tff" or "bff" if it is marked as interlaced, "?" if that is not known. edge: what is special about the frame that
    is asked for, "first" and "last" of the video; `edges`, one set for all frames of a graph: where that made a difference.
    """

    def __init__(self, fmt, w, h, full=None, matrix=None, like=STOCK, field=None, edge=()):
        self.first = (fmt, w, h)
        self.window, self.around, self.several, self.view = Window(), False, False, ()
        self.timed = False  # made by a filter over time
        self.field, self.edge, self.edges, self.square = field, frozenset(edge), set(), True
        self.states = []  # their sizes; one list for all frames of a graph, like nodes
        self.reports = []  # what the measuring filters print of them (vision_ffmpeg_measure), one list too
        # the inputs it is made of, by number; how the frames of several go together, and the (prefix, format and size) of each
        self.sources, self.syncs, self.inputs = frozenset({0}), [], [("x", self.first)]
        self.timing = None  # (ticks of the time base per frame, ticks per second), if the times of the frames are known
        self.drawn = []  # the sources that move: (prefix of the planes, format and size, [name, arguments, format]), one list too
        self.nodes, self.count, self.full, self.matrix, self.like = [], itertools.count(1), full, matrix, like
        self._be(fmt, w, h)
        self.names = _names("x", len(self.sub))

    def _be(self, fmt, w, h):
        self.fmt, self.w, self.h = ALIAS.get(fmt, fmt), w, h
        self.sub, self.comps, self.limited = FORMATS[fmt]
        self.lines = [[] for _ in self.sub]

    def size(self, p):
        sw, sh = self.sub[p]
        return -(-self.h >> sh), -(-self.w >> sw) * (2 if self.fmt == "gray16le" else 1)

    def shape(self):
        """The shape of a frame as an array, for a packed format; else one for each plane."""
        return [(self.h, self.w, len(self.sub))] if self.fmt in PACKED else [self.size(p) for p in range(len(self.sub))]

    def all(self, *lines):
        for own in self.lines:
            own += lines

    def _name(self):
        return f"t{next(self.count)}"

    def fork(self):
        """One more frame that is this one now."""
        self.flush()
        f = copy.copy(self)
        f.names, f.lines = list(self.names), [[] for _ in self.sub]
        return f

    def at(self, k):
        """One more frame: this one, made of the frames that come k later in the video."""
        self.flush()
        made = {o: n for n in self.nodes for o in n.output}

        def later(name):
            base, _, t = name.partition("@")
            new = f"{base}@{int(t or 0) + k}".removesuffix("@0")
            if name in made and new not in made:
                n = made[name]
                ins, outs = [later(i) for i in n.input], [f"{b}@{int(t or 0) + k}".removesuffix("@0") for b, _, t in (o.partition("@") for o in n.output)]
                m = copy.deepcopy(n)
                m.input[:], m.output[:] = ins, outs
                self.nodes.append(m)
                made.update(dict.fromkeys(outs, m))
            return new
        f = self.fork()
        if k:
            f.names, f.around = [later(n) for n in self.names], True
        return f

    def times(self, offsets, repeat=True, **window):
        """The frames that come this much later, for a filter over time. repeat: before the first frame and behind the last one
        the filter takes these again; else it makes no frames there, as `window` (see Window) says."""
        w = self.window
        if self.states:
            raise ValueError("behind a filter that goes from frame to frame")
        if w.step != 1 or w.full or self.edges or self.several or repeat and (self.around or w != Window()):
            raise ValueError("behind another filter over time")
        w = w._replace(first=w.first + window.get("first", 0), after=w.after + window.get("after", 0), late=w.late + window.get("late", 0),
                       step=window.get("step", 1), full=window.get("full", False), least=max(w.least, window.get("least", 1)),
                       end=max(w.end, window.get("end", 1)))
        out = [self.at(k) for k in offsets]
        for f in out:
            f.window, f.timed = w, True
        return out

    def reorder(self, *op):
        """The video that the filters behind see is this one with its frames taken out, again or in another order (see view_of).
        The filters before work on a frame by itself, so it does not matter that they come first."""
        if self.timed or self.several:
            raise ValueError("behind another filter over time")
        if self.states:
            raise ValueError("behind a filter that goes from frame to frame")
        if any(v.startswith("fps:") for v in self.view):
            raise ValueError("behind fps")
        if any(v.startswith("decimate:") for v in self.view):
            raise ValueError("behind decimate, which changes the rate")
        if any(v.split(":")[0] in vision_filters_content.NAMES for v in self.view) and op != ("setpts", "count"):
            raise ValueError("behind a filter that keeps frames by what is in them: only setpts=N/FRAME_RATE/TB")
        if self.numbered():
            raise ValueError("behind a filter that counts the frames")
        self.view = (*self.view, ":".join(map(str, op)))

    def number(self):
        """The name of an input that has the number of the frame among those of the video, as four bytes, the least first."""
        if self.timed or self.several:
            raise ValueError("behind another filter over time")
        return NUMBER

    def state(self, size):
        """(name of an input, name of the output that is its value for the next frame): an image of this size that goes from each
        frame of the video to the one behind it. Before the first frame it is zeros. The frames must come one after the other."""
        if self.several or self.window.step != 1 or self.window.full:
            raise ValueError("behind a filter that does not make one frame after the other")
        name = f"{STATE}{len(self.states)}"
        self.states.append(tuple(size))
        return name, f"{name}_new"

    def numbered(self):
        """Whether the planes are made of the number of their frame."""
        self.flush()
        need = set(self.names)
        for n in reversed(self.nodes):
            if need & set(n.output):
                need |= set(n.input)
        return any(i.partition("@")[0] == NUMBER for i in need)

    def interlaced(self):
        """The field that comes first if the frame is marked as interlaced, else None."""
        if self.field == "?":
            raise ValueError("the frames are marked as interlaced, each for itself: say which field is first, if the filter has an option for that")
        return self.field

    def on(self, planes, name, others=(), out=None, **attrs):
        """An operator of vision_filters on some planes, with the same planes of `others`, that makes the planes `out`."""
        for f in (self, *others):
            f.flush()
        outs = [self._name() for _ in out or planes]
        self._node(name, [f.names[p] for p in planes for f in (self, *others)], outs, **attrs)
        for p, n in zip(out or planes, outs):
            self.names[p] = n

    def _node(self, name, inp, out, **attrs):
        self.nodes.append(vision_onnx.custom_node(vision_onnx.FF, name, inp, out, **attrs))

    def flush(self):
        """The planes' lines as nodes."""
        for p, lines in enumerate(self.lines):
            for line in lines:
                out = self._name()
                node = vision_onnx.node_of(line, self.names[p], out)
                if node.op_type == "LUT":
                    node = vision_onnx.custom_node(vision_onnx.FF, "lut", self.names[p], out, table=list(node.attribute[0].ints))
                self.nodes.append(node)
                self.names[p] = out
        self.lines = [[] for _ in self.sub]

    def scale(self, fmt, w, h, flags, **more):
        """more: in_range and out_range (None, or 1 for full), in_matrix and out_matrix (None: not given), params"""
        o = {"in_range": None, "out_range": None, "in_matrix": "auto", "out_matrix": None, "params": [math.nan] * 2} | more
        if (fmt, w, h) == (self.fmt, self.w, self.h) and o["out_matrix"] is None and o["in_range"] == o["out_range"]:
            return
        if {self.fmt, fmt} & set(vision_ffmpeg_float.FORMATS):
            raise ValueError("scale: to and from float frames ffmpeg converts through YUV, which is not modelled")
        if "gray16le" in (self.fmt, fmt):
            raise ValueError("scale: gray16le frames are only the maps of remap, in that format from the start")
        self.flush()
        if {"a", "x"} & {*self.comps, *FORMATS[fmt][1]}:
            return self._alpha(fmt, w, h, flags, **more)
        grey = self.fmt == "gray"
        source = next(int(v) for v in (o["in_range"], self.full, grey) if v is not None)
        if grey and not source:
            raise ValueError("scale: gray frames of the limited range")
        if o["in_matrix"] == "auto" and self.matrix:
            o["in_matrix"] = self.matrix
        full = int(fmt == "gray") if o["out_range"] is None else o["out_range"]
        outs = [self._name() for _ in FORMATS[fmt][0]]
        self.nodes.append(vision_onnx.custom_node(
            vision_onnx.FF, "scale", self.names, outs, width=w, height=h, flags="+".join(sorted(vision_swscale.parse_flags(flags))),
            in_format=self.fmt, out_format=fmt, in_range=source, out_range=full, in_matrix=o["in_matrix"],
            out_matrix=o["out_matrix"] or o["in_matrix"], params=o["params"]))
        self.names = outs
        self._be(fmt, w, h)
        self.full = bool(full)
        if fmt in RGB:
            self.matrix = None


    def _alpha(self, fmt, w, h, flags, **more):
        """`scale` from or to a format with a fourth component. Only where ffmpeg does the same as with three of them: of one size,
        and between RGB and YUV those formats for which that is so."""
        if (w, h) != (self.w, self.h):
            raise ValueError(f"scaling {self.fmt} to {fmt}: put a format=... without alpha before")
        comps, have = FORMATS[fmt][1], self.comps
        rgb, was = fmt in RGB, self.fmt in RGB
        if rgb != was:
            if was and have != "gbr" and not set(comps) & {"a", "x"} and not (w % 2 and FORMATS[fmt][0][-1][0]):
                self._alpha("gbrp", w, h, flags)
                return self.scale(fmt, w, h, flags, **more)
            if rgb and self.fmt in (("gray", "yuv444p") if fmt in ("argb", "abgr", "gbrap") else ("gray", "yuv420p", "yuv422p", "yuv444p")):
                self.scale("rgb24", w, h, flags, **more)
                return self._alpha(fmt, w, h, flags)
            raise ValueError(f"{self.fmt} to {fmt}: put a format=... between the two")
        if any(v is not None and v != "auto" and v == v for k, v in more.items() if k != "params"):
            raise ValueError(f"scale: a range or a matrix for {self.fmt} to {fmt}")
        if set(comps) ^ set(have) == {"a", "x"} or fmt == "gbrap" and "a" in have or not rgb and (self.full or self.sub[:3] != FORMATS[fmt][0][:3]):
            raise ValueError(f"{self.fmt} to {fmt}: put a format=... between the two")
        names = dict(zip(have, self.names))
        for c in set(comps) - set(have):
            names[c] = self._name()
            self._node("opaque", self.names[:1], [names[c]])
        self.names = [names[c] for c in comps]
        self._be(fmt, w, h)
        self.full = False
        if rgb:
            self.matrix = None


class Window(typing.NamedTuple):
    """Of which frames of the video the results are, for an input of n frames that are numbered from 0.

    The results come in groups. Group i is made around the frame t = first + i * step: the input x0@k is of the frame t + k, or if
    there is none, of the first frame or of frame n - end, so the last one. A result is there if the frame t + after is, and a group ends with its first
    result that is not. Its time is that of the frame t + late; the others of a group are at equal times up to the next group.
    full: a rest of the video that makes no whole group would make a frame of another kind. least: how many frames there must be."""
    first: int = 0
    step: int = 1
    after: int = 0
    late: int = 0
    full: bool = False
    least: int = 1
    end: int = 1


def _names(v, n):
    return [v] if n == 1 else [f"{v}{p}" for p in range(n)]


def _table(values):
    return "table " + " ".join(map(str, values))


def _integer(d, what):
    if not (math.isfinite(d) and abs(d) < 2 ** 31):
        raise ValueError(f"{what} is {d}")
    return d


def _planar(f, name):
    if f.fmt in PACKED:
        raise ValueError(f"{name} would convert {f.fmt}")


def _negate(f, args, _):
    o = options("negate", args, ["components", "negate_alpha"])
    comps = "y" if f.fmt == "gray" else f.comps
    if "x" in comps:
        raise ValueError(f"negate would convert {f.fmt}")
    if "components" in o:
        if f.fmt in ("rgb24", "bgr24"):
            _planar(f, "negate of some components")
        names = o["components"].split("+")
        if not all(len(n) == 1 and n in comps for n in names):
            raise ValueError(f"negate: the components {o['components']} of {f.fmt}")
    else:
        names = comps if switch(o.get("negate_alpha", "0")) and f.fmt not in PACKED else comps.replace("a", "")  # as ffmpeg does it
    for p in {comps.index(n) for n in names}:
        f.lines[p].append("negate")


def _lut(f, args, _):
    o = options("lut", args, ["c0/y/r", "c1/u/g", "c2/v/b", "c3/a"])

    def level(e):
        return (e["clipval"] - e["minval"]) / (e["maxval"] - e["minval"])

    def scaled(e, v):
        return v * (e["maxval"] - e["minval"]) + e["minval"]

    def bt709(e, g):
        v = level(e)
        return scaled(e, 4.5 * v if v < 0.018 else 1.099 * math.pow(v, 1.0 / g) - 0.099)
    if "x" in f.comps:
        raise ValueError(f"lut would convert {f.fmt}")
    funcs = {"gammaval": lambda e, g: scaled(e, math.pow(level(e), g)), "gammaval709": bt709}
    for p in range(len(f.lines)):
        comp = "rgba".index(f.comps[p]) if f.fmt in RGB else p
        text = o.get(f"c{comp}", "clipval")
        e = Expression(text, ("w", "h", "val", "maxval", "minval", "negval", "clipval"), funcs)
        lo, hi = (16, 240 if p else 235) if f.limited and comp < 3 else (0, 255)
        t = []
        for v in range(256):
            r = e({"w": f.w, "h": f.h, "val": v, "maxval": hi, "minval": lo, "negval": min(max(lo + hi - v, lo), hi),
                   "clipval": min(max(v, lo), hi)})
            t.append(min(max(int(_integer(r, f"lut: '{text}' of {v}")), 0), 255))
        if t != list(range(256)):
            f.lines[p].append(_table(t))


def _limiter(f, args, _):
    _planar(f, "limiter")
    o = options("limiter", args, ["min", "max", "planes"])
    lo, hi, planes = (int(number(o.get(k, d))) for k, d in (("min", "0"), ("max", "65535"), ("planes", "15")))
    lo, hi = min(lo, 255), min(hi, 255)
    if lo > hi:
        raise ValueError("limiter: min is more than max")
    for p, own in enumerate(f.lines):
        if planes >> p & 1:
            own.append(_table([min(max(v, lo), hi) for v in range(256)]))


def _plain(*lines):
    def add(f, args, _):
        if args:
            raise ValueError("an option for a filter that has none")
        f.all(*lines)
    return add


def _waits(name, order):
    """realtime and cue: they hold frames back and hand them on as they are."""
    def add(f, args, _):
        options(name, args, order)
    return add


def _transpose(f, args, _):
    names = {"cclock_flip": 0, "clock": 1, "cclock": 2, "clock_flip": 3}
    o = options("transpose", args, ["dir", "passthrough"], names)
    d = int(number(str(o.get("dir", 0))))
    if o.get("passthrough", "none") not in ("none", "0") or d not in range(4):
        raise ValueError("transpose: passthrough is not supported")
    if any(a != b for a, b in f.sub):
        raise ValueError(f"transpose would convert {f.fmt}")
    f.all("transpose", *([], ["hflip"], ["vflip"], ["hflip", "vflip"])[d])
    f.w, f.h = f.h, f.w


def _crop(f, args, _):
    o = options("crop", args, ["w/out_w", "h/out_h", "x", "y", "keep_aspect", "exact"])
    sw, sh = max(s[0] for s in f.sub), max(s[1] for s in f.sub)
    env = dict.fromkeys(("x", "y", "out_w", "ow", "out_h", "oh", "t"), math.nan)
    env |= {"in_w": f.w, "iw": f.w, "in_h": f.h, "ih": f.h, "a": float(np.float32(f.w) / f.h), "hsub": 1 << sw, "vsub": 1 << sh, "n": 0}
    e = {k: Expression(o.get(k, d), env) for k, d in (("w", "iw"), ("h", "ih"), ("x", "(in_w-out_w)/2"), ("y", "(in_h-out_h)/2"))}
    if any(x.used & {"n", "t"} for x in e.values()) or e["w"].used & {"x", "y"} or e["h"].used & {"x", "y"}:
        raise ValueError("crop: a position that depends on time, or a size that depends on the position")

    def let(names, x):
        v = x(env)
        env.update(dict.fromkeys(names, v))
        return v

    def lrint(v, what):
        return round(_integer(v, f"crop: {what}"))
    let(("out_w", "ow"), e["w"])
    h = lrint(let(("out_h", "oh"), e["h"]), "h")
    w = lrint(let(("out_w", "ow"), e["w"]), "w")
    exact = o.get("exact", "0") in ("1", "true", "yes", "on", "enable", "enabled")
    even = (lambda v, s: v) if exact else (lambda v, s: v & ~((1 << s) - 1))
    w, h = even(w, sw), even(h, sh)
    if not (0 < w <= f.w and 0 < h <= f.h):
        raise ValueError(f"crop: {w}x{h} of {f.w}x{f.h}")
    let(("x",), e["x"])
    y = lrint(let(("y",), e["y"]), "y")
    x = lrint(let(("x",), e["x"]), "x")
    x, y = even(min(max(x, 0), f.w - w), sw), even(min(max(y, 0), f.h - h), sh)
    for own, (a, b) in zip(f.lines, f.sub):
        own.append(f"crop {y >> b} {x >> a} {-(-h >> b)} {-(-w >> a)}")
    f.w, f.h = w, h


def _convolution(f, args, like):
    _planar(f, "convolution")
    o = options("convolution", args, [f"{p}{k}" for k in ("m", "rdiv", "bias", "mode") for p in range(4)])
    border, reads_rdiv = like[:2]
    for p, own in enumerate(f.lines):
        text = o.get(f"{p}m", "0 0 0 0 1 0 0 0 0")
        if o.get(f"{p}mode", "square") not in ("square", "0"):
            raise ValueError("convolution: only square matrices")
        if not re.fullmatch(r"\s*[-+]?\d+([ |]+[-+]?\d+)*\s*", text):
            raise ValueError(f"convolution: the matrix '{text}'")
        m = [int(v) for v in re.split(r"[ |]+", text.strip())]
        if len(m) not in (9, 25, 49):
            raise ValueError(f"convolution: a matrix of {len(m)} numbers")
        rdiv = float(np.float32(number(o.get(f"{p}rdiv", "0")))) if reads_rdiv else 0
        rdiv = rdiv or float(np.float32(1.0 / (sum(m) or 1)))
        bias = float(np.float32(number(o.get(f"{p}bias", "0"))))
        if sum(map(abs, m)) == 1 and m[len(m) // 2] == 1 and rdiv == 1 and bias == 0:
            continue
        if rdiv <= 0:
            raise ValueError("convolution: a matrix with a negative sum")
        own.append(vision_onnx.filter_of(vision_onnx.custom_node(
            vision_onnx.FF, "convolution", "x", "y", matrix=m, rdiv=rdiv, bias=bias, border=border)))


_SCALE = ["w/width", "h/height", "flags", "interl", "size/s", "in_color_matrix", "out_color_matrix", "in_range", "out_range",
          "force_original_aspect_ratio", "force_divisible_by", "param0", "param1", "eval"]
_RANGES = dict.fromkeys(("auto", "unknown", "0"), None) | dict.fromkeys(("full", "jpeg", "pc", "2"), 1) | dict.fromkeys(("limited", "mpeg", "tv", "1"), 0)


def _near(a, b, c):
    """av_rescale: a * b / c, halves away from 0."""
    return (a * b + c // 2) // c


def _scale(f, args, flags, fmt, ref=None):
    """fmt: the pixel format that what follows wants. ref: the frame whose size the expressions are about, if it is not this one."""
    o = options("scale", args, _SCALE)
    if o.get("interl", "0") not in ("0", "false", "no", "off") or o.get("eval", "init") not in ("init", "0"):
        raise ValueError("scale: only frames that are not interlaced, and eval=init")
    if "w" in o and "h" not in o and "size" not in o:
        o["size"] = o.pop("w")
    if "size" in o:
        if "w" in o or "h" in o:
            raise ValueError("scale: a size, and a width or a height")
        o["w"], o["h"] = map(str, parse_size(o["size"]))
    r = ref or f
    sub, to, own = (tuple(max(s[i] for s in FORMATS[x][0]) for i in (0, 1)) for x in (r.fmt, fmt, f.fmt))
    env = dict.fromkeys(("out_w", "ow", "out_h", "oh"), float(-2 ** 31))
    env |= {"in_w": r.w, "iw": r.w, "in_h": r.h, "ih": r.h, "a": r.w / r.h, "hsub": 1 << sub[0], "vsub": 1 << sub[1],
            "ohsub": 1 << to[0], "ovsub": 1 << to[1]}
    if ref:
        env |= {"main_w": f.w, "main_h": f.h, "main_a": f.w / f.h, "main_hsub": 1 << own[0], "main_vsub": 1 << own[1]}
    ew, eh = Expression(o.get("w", "iw"), env), Expression(o.get("h", "ih"), env)

    def let(names, e, else_):
        v = int(_integer(e(env), "scale: a size")) or else_
        env.update(dict.fromkeys(names, float(v)))
        return v
    let(("out_w", "ow"), ew, r.w)
    h = let(("out_h", "oh"), eh, r.h)
    w = let(("out_w", "ow"), ew, r.w)
    by_w, by_h = max(-w, 1), max(-h, 1)
    if w < 0 and h < 0:
        w, h = r.w, r.h
    if w < 0:
        w = _near(h, r.w, r.h * by_w) * by_w
    if h < 0:
        h = _near(w, r.h, r.w * by_h) * by_h
    keep, by = o.get("force_original_aspect_ratio", "0"), int(number(o.get("force_divisible_by", "1")))
    keep = {"disable": "0", "decrease": "1", "increase": "2"}.get(keep, keep)
    if keep not in ("0", "1", "2") or not 1 <= by <= 256:
        raise ValueError("scale: force_original_aspect_ratio or force_divisible_by")
    if keep != "0":
        fit = _near(h, r.w, r.h * by) * by, _near(w, r.h, r.w * by) * by
        w, h = (min if keep == "1" else max)(fit[0], w), (min if keep == "1" else max)(fit[1], h)
        up = by - 1 if keep == "2" else 0
        w, h = (w + up) // by * by, (h + up) // by * by
    ranges = {}
    for k in ("in_range", "out_range"):
        if o.get(k, "auto") not in _RANGES:
            raise ValueError(f"scale: {k}={o[k]}")
        ranges[k] = _RANGES[o.get(k, "auto")]
    for k in ("in_color_matrix", "out_color_matrix"):
        if k in o and o[k] not in vision_swscale.MATRICES:
            raise ValueError(f"scale: {k}={o[k]}")
    if w < 1 or h < 1 or w * h > 2 ** 28:
        raise ValueError(f"scale to {w}x{h}")
    f.scale(fmt, w, h, o.get("flags", flags), **ranges, in_matrix=o.get("in_color_matrix", "auto"), out_matrix=o.get("out_color_matrix"),
            params=[number(o[k]) if k in o else math.nan for k in ("param0", "param1")])


FILTERS = {"negate": _negate, "lut": _lut, "lutyuv": _lut, "lutrgb": _lut, "limiter": _limiter, "hflip": _plain("hflip"),
           "vflip": _plain("vflip"), "transpose": _transpose, "crop": _crop, "convolution": _convolution,
           "null": _plain(), "copy": _plain(), "pixdesctest": _plain(),
           "realtime": _waits("realtime", ["limit", "speed"]), "cue": _waits("cue", ["cue", "preroll", "buffer"])}


def _format(name, args, now):
    """The pixel format that a `format` leaves frames of the format `now` in."""
    o = options(name, args, ["pix_fmts"])
    fmts = [ALIAS.get(v, v) for v in o.get("pix_fmts", "").split("|")]
    if name == "noformat" and now and now not in fmts:
        return now
    if name == "noformat" or (now not in fmts and len(fmts) != 1):
        raise ValueError(f"{name}={args} chooses what to convert {now or 'the frames'} to")
    fmt = now if now in fmts else fmts[0]
    if fmt not in FORMATS:
        raise ValueError(f"the pixel format {fmt} is not supported (there are {', '.join(FORMATS)})")
    return fmt


KNOWN = {*FILTERS, *vision_ffmpeg_filters.FILTERS, *vision_ffmpeg_float.FILTERS, *vision_ffmpeg_sources.SOURCES, *vision_ffmpeg_moving.MOVING, "format", "noformat", "scale", "scale2ref"}


def _wanted(steps, link, now):
    """The pixel format that a `scale` which makes `link` converts to: what the next `format` wants, if no other `scale` can."""
    mixed, todo, out = False, [link], set()
    while todo:
        link = todo.pop()
        name, args, _, outs = next((s for s in steps if link in s[2]), (None,) * 4)
        if name in (None, "scale", "scale2ref", "extractplanes", "alphaextract", "mergeplanes"):
            out.add(now)
        elif name in ("format", "noformat"):
            out.add(_format(name, args, now))
        else:
            mixed |= vision_ffmpeg_filters.pads(name, args) != (1, 1)
            todo += outs
    if len(out) > 1 or mixed and out != {now}:
        raise ValueError(f"scale: put a format=... behind it, for what follows does not say which one it makes of {now}")
    return out.pop()


# The names of the planes of the second, third and fourth input
PREFIX = "uvw"
# Filters of several videos, and which frames go together (framesync.c): as many as the longest has, the last of each
# again; up to the end of the shortest; or as many as the first has. main: as longest, but the first must not end first
SYNC = dict.fromkeys("""overlay blend hstack vstack xstack xmedian mix lut2 maskedmin maskedmax maskedmerge maskedclamp maskedthreshold limitdiff
alphamerge midequalizer haldclut morpho varblur multiply psnr identity msad ssim corr""".split(), "longest") | {"mergeplanes": "shortest", "vif": "shortest", "threshold": "shortest", "displace": "first",
                                                          "premultiply": "main", "unpremultiply": "main", "remap": "first",
                                                          "streamselect": "shortest"}
# These say it themselves (vision_ffmpeg_time), and scale2ref puts no frames together: each of its results is of one video
OWN_SYNC = ("xfade", "concat", "freezeframes", "scale2ref")


def _across(name, args):
    """For a filter whose inputs are different videos: (which frames go together, its arguments without that)."""
    if name in OWN_SYNC:
        return None, args
    if name not in SYNC:
        raise ValueError(f"{name}: of two videos")
    if name == "vif" and args:
        raise ValueError("vif: has no options")
    rule, kept = SYNC[name], []
    for part in args.split(":") if args else []:
        key, _, value = (v.strip() for v in part.partition("="))
        if key == "shortest" and value in ("1", "true", "0", "false"):
            rule = "shortest" if value in ("1", "true") else rule
        elif key == "eof_action" and value in ("repeat", "0", "endall", "1"):
            rule = "shortest" if value in ("endall", "1") else rule
        elif key == "repeatlast" and value in ("1", "true"):
            pass
        elif key == "duration" and name == "mix" and value in ("longest", "0", "shortest", "1", "first", "2"):
            rule = {"0": "longest", "1": "shortest", "2": "first"}.get(value, value)
        elif key in ("shortest", "eof_action", "repeatlast", "ts_sync_mode"):
            raise ValueError(f"{name}: {part} with two videos")
        else:
            kept.append(part)
    return rule, ":".join(kept)


SOURCE_NAMES = {*vision_ffmpeg_sources.SOURCES, *vision_ffmpeg_moving.MOVING}


def filters(text, w=None, h=None, fmt=None, like=STOCK, after=(), flags="", full=None, matrix=None, field=None, edge=(), timing=None, others=()):
    """A filter graph's text -> the Frame it answers, or if it makes several of one, a list of them, for frames of w x h in the pixel format fmt.
    after: more filters [(name, arguments)]; flags: -sws_flags; full, matrix, field: how the frames are marked;
    others: for the second input and those behind it, the arguments w, h, fmt, full, matrix and field of its frames, or None;
    edge: whether it is for the first or the last group of results, see Frame."""
    steps, end = link(text, vision_ffmpeg_filters.pads) if text and text.strip() else ([], None)
    for i, (name, args) in enumerate(after):
        steps.append((name, args, [end], [("after", i)]))
        end = ("after", i)
    frames = {}
    video = any(k is None or str(k).startswith("#") for s in steps for k in s[2])
    base = None  # what the frames of the sources share with those of the videos
    if any(s[0] in SOURCE_NAMES for s in steps):
        if video:
            generated = set()
            for name, args, ins, outs in steps:
                if name in SOURCE_NAMES or ins and generated.issuperset(ins):
                    generated.update(outs)
                elif fmt is None and name in ("format", "noformat") and sum(None in s[2] for s in steps) == 1:
                    fmt = _format(name, args, None)
            frames.update(_inputs(steps, others, fmt, w, h, full, matrix, like, field, edge, timing))
            base = frames[None][0]
        else:
            base = Frame("gray", 1, 1, like=like)
            base.inputs, base.timing = [], timing
    for i, (name, args, ins, outs) in enumerate(steps):
        if fmt is None and name in ("format", "noformat") and sum(None in s[2] for s in steps) == 1:
            fmt = _format(name, args, None)
        if None not in frames and any(k is None or str(k).startswith("#") for k in ins):
            frames.update(_inputs(steps, others, fmt, w, h, full, matrix, like, field, edge, timing))
        if name not in KNOWN:
            raise ValueError(f"the filter {name} is not supported (there are {', '.join(sorted(KNOWN))})")
        if name in SOURCE_NAMES:
            frames[outs[0]] = Results([_source(name, args, steps[i + 1:], outs[0], base, video)])
            continue
        got = [Results(f.fork() for f in frames[k]) if k is None or str(k).startswith("#") else frames.pop(k) for k in ins]
        rule, sources = None, frozenset().union(*(f.sources for g in got for f in g))
        if frozenset() in (kinds := {f.sources for g in got for f in g}) and len(kinds) > 1:
            args = _with_source(name, args, got)
        elif len(kinds) > 1:
            try:
                rule, args = _across(name, args)
            except ValueError as e:
                raise ValueError(str(e)) from None
        if len({tuple((f.window, f.view) for f in g) for g in got}) > 1:
            raise ValueError(f"{name}: its inputs have frames at different times")
        made = [_one(name, args, list(mine), steps[i + 1:], outs, like, flags) for mine in zip(*got)]
        for m in made:
            for j, f in enumerate(m):
                f.sources = got[j][0].sources if name == "scale2ref" else sources
        if rule:
            made[0][0].syncs.append((rule,))
        if any(isinstance(m, Results) for m in made):
            if len(made) > 1:
                raise ValueError(f"{name}: behind another filter over time")
            for f in made[0]:
                f.several = True
            frames[outs[0]] = made[0]
        else:
            frames.update((o, Results(m[j] for m in made)) for j, o in enumerate(outs))
    got = frames[end] if steps else Results([_frame(fmt, w, h, full, matrix, like, field, edge, timing=timing)])
    if not got[0].sources and (len(got) > 1 or got[0].window != Window() or got[0].view or got[0].states or got[0].numbered()):
        raise ValueError("a filter over time, or one that counts the frames, of a source alone")
    if got[0].drawn and (len(got) > 1 or len(got[0].inputs) > 1 or got[0].window != Window() or got[0].view or got[0].states or got[0].numbered() or got[0].timed or got[0].around):
        raise ValueError("a source that moves, with a filter over time, one that counts the frames, or a second video")
    if len(got[0].inputs) > 1:
        _together(got)
    return got if len(got) > 1 else got[0]


def _source(name, args, later, link, base, video):
    """The frame of a source. That of vision_ffmpeg_sources has constants for its planes, that of vision_ffmpeg_moving inputs of
    the model, which are drawn for it. video: whether the graph reads one."""
    moving = name in vision_ffmpeg_moving.MOVING
    if moving:
        layouts, named = vision_ffmpeg_moving.MOVING[name][1:]
    else:
        layouts, named = vision_ffmpeg_sources.SOURCES[name][1], False
    behind = next((s for s in later if link in s[2]), None)
    if len(layouts) == 1 and not named:
        fmt = layouts[0]
    elif behind and behind[0] == "format":
        fmt = _format(*behind[:2], None)
        if fmt not in layouts:
            raise ValueError(f"{name} does not draw in {fmt}")
    else:
        raise ValueError(f"{name}: put format=... right behind it, for it draws in several formats" if len(layouts) > 1 else
                         f"{name}: put format={layouts[0]} right behind it")
    source = vision_ffmpeg_moving if moving else vision_ffmpeg_sources
    try:
        got = source.picture(name, args, fmt, FORMATS[fmt], parse_size)
        if moving:
            (w, h), full, matrix, seconds, _ = got
        else:
            (w, h), planes, full, matrix, seconds = got
        rate = vision_ffmpeg_sources.rate(source.read(name, args))
    except ValueError as e:
        raise ValueError(str(e) if name in str(e) else f"{name}={args}: {e}") from None
    if video:  # the frames go together by their times
        step, second = base.timing or (1, 25)
        if rate != fractions.Fraction(second) / step:
            raise ValueError(f"{name}: a rate of {rate}, which is not that of the video")
        if seconds is not None:
            raise ValueError(f"{name}: a source that ends, next to a video")
    f = Frame(fmt, w, h, full, matrix, base.like)
    f.nodes, f.count, f.states, f.edges, f.syncs, f.inputs, f.timing = base.nodes, base.count, base.states, base.edges, base.syncs, base.inputs, base.timing
    f.drawn, f.sources = base.drawn, frozenset()
    if moving:
        f.names = _names(f"d{len(f.drawn)}_", len(f.sub))
        f.drawn.append((f"d{len(f.drawn)}_", f.first, [name, args, fmt]))
        return f
    f.names = [f._name() for _ in planes]
    for out, plane in zip(f.names, planes):
        f.nodes.append(helper.make_node("Constant", [], [out], value=numpy_helper.from_array(plane[None, None], out)))
    return f


def _with_source(name, args, got):
    """For a filter of a source and the video: its arguments without what says when it ends. A source never does, so the filter
    must end with the video."""
    if len({f.sources for g in got for f in g if f.sources}) > 1:
        raise ValueError(f"{name}: of a source and two videos")
    if any(len(g) > 1 or f.window != Window() or f.view or f.timed for g in got for f in g):
        raise ValueError(f"{name}: of a source and a filter over time")
    rule, args = _across(name, args)
    if not (rule == "shortest" or rule == "first" and got[0][0].sources):
        raise ValueError(f"{name}: its source never ends, say shortest=1")
    return args


def _inputs(steps, others, fmt, w, h, full, matrix, like, field, edge, timing):
    """The frames of the videos that the graph reads, by the name of their link; that of the first is returned, the others
    are put where `filters` finds them."""
    first = _frame(fmt, w, h, full, matrix, like, field, edge, timing=timing)
    links = sorted({k for s in steps for k in s[2] if str(k).startswith("#")})
    extra = {}
    for name in links:
        k = int(name[1:])
        if k > len(others) or others[k - 1] is None:
            raise ValueError(f"the graph reads the video of input {k}, and there is none")
        o = others[k - 1]
        f = _frame(o["fmt"], o["w"], o["h"], o["full"], o["matrix"], like, o["field"], edge, timing=timing)
        f.nodes, f.count, f.states, f.edges, f.syncs, f.inputs = first.nodes, first.count, first.states, first.edges, first.syncs, first.inputs
        f.reports, f.drawn = first.reports, first.drawn
        f.names, f.sources = _names(PREFIX[k - 1], len(f.sub)), frozenset({k})
        first.inputs.append((PREFIX[k - 1], f.first))
        extra[name] = Results([f])
    return {None: Results([first])} | extra


def _together(got):
    """What a graph of several videos may not have: a frame must be that of one number, or of the two that the sync says."""
    f = got[0]
    rules = set(f.syncs)
    if len(got) > 1 or f.window != Window() or f.view or len(f.states) != sum(r["n"] for r in f.reports if r["kind"] in vision_ffmpeg_measure.PAIRS) or f.edges or f.several or f.timed:
        raise ValueError("a filter over time, and several videos")
    if len(rules) != 1 or f.syncs[0][0] not in ("longest", "shortest", "first", "main") and len(f.syncs) != 1:
        raise ValueError("the videos are put together in two ways: " + ", ".join(sorted(":".join(map(str, r)) for r in f.syncs)))
    f.flush()
    if any(n.op_type not in ("xfade", "either") and any(i.partition("@")[0] == NUMBER for i in n.input) for n in f.nodes):
        raise ValueError("a filter that counts the frames, and several videos")


def _one(name, args, mine, steps, outs, like, flags):
    """What a filter makes of the frames of its inputs: a list with a frame for each output, or Results. steps: the filters behind it."""
    f = mine[0]
    if name != "remap" and any(g.fmt == "gray16le" for g in mine):
        raise ValueError(f"{name} of gray16le frames: they are only the maps of remap")
    try:
        if name == "split" and f.fmt in vision_ffmpeg_float.FORMATS:
            f = [f.fork() for _ in outs]
        elif any(g.fmt in vision_ffmpeg_float.FORMATS for g in mine) and name not in ("format", "noformat", "scale", "null", "copy"):
            if name not in vision_ffmpeg_float.FILTERS:
                raise ValueError(f"{name} of float frames is not supported (there are {', '.join(sorted(vision_ffmpeg_float.FILTERS))})")
            if name == "multiply" and any(g.fmt != f.fmt for g in mine):
                raise ValueError("multiply: two float videos")
            vision_ffmpeg_float.FILTERS[name](f, args, *mine[1:])
        elif name in vision_ffmpeg_float.FILTERS and name not in FILTERS and name not in vision_ffmpeg_filters.FILTERS:
            raise ValueError(f"{name} would convert {f.fmt}")
        elif name in ("format", "noformat"):
            f.scale(_format(name, args, f.fmt), f.w, f.h, flags)
        elif name == "scale":
            _scale(f, args, flags, _wanted(steps, outs[0], f.fmt))
        elif name == "scale2ref":
            _scale(f, args, flags, _wanted(steps, outs[0], f.fmt), mine[1])
            f = [f, mine[1]]
        elif name in FILTERS:
            if name == {"yuv": "lutrgb", "rgb": "lutyuv"}["rgb" if f.fmt in RGB else "yuv"] or (name == "lutyuv" and f.fmt == "gray"):
                raise ValueError(f"{name} would convert {f.fmt}")
            FILTERS[name](f, args, like)
        else:
            fmts, order, run = vision_ffmpeg_filters.FILTERS[name]
            for g in mine:
                if g.fmt not in fmts:
                    raise ValueError(f"{name} would convert {g.fmt}")
            f = run(mine, options(name, args, order))
    except (ValueError, OverflowError, ZeroDivisionError) as e:
        raise ValueError(f"{name}={args}: {e}" if name not in str(e) else str(e)) from None
    return f if isinstance(f, list) else [f]


def _frame(fmt, w, h, *marks, timing=None):
    if fmt is None:
        raise ValueError("the pixel format of the frames is not known: begin the filters with format=..., or give -pix_fmt before -i")
    if fmt not in FORMATS:
        raise ValueError(f"the pixel format {fmt} is not supported (there are {', '.join(FORMATS)})")
    if not w:
        raise ValueError("the size of the frames is not known: give --size WxH, or -s before -i")
    frame = Frame(fmt, w, h, *marks)
    frame.timing = timing
    return frame


# --- The command line.

# Options that do not change what a frame looks like, up to what the encoder does: without and with a value
SWITCHES = "y n hide_banner nostdin stats nostats an sn dn shortest re noautorotate".split()
VALUES = """v loglevel c codec c:v codec:v vcodec c:a codec:a acodec b b:v b:a crf q q:v qp preset tune profile:v level g bf threads
filter_threads filter_complex_threads f r framerate ss t to frames frames:v vframes loop stream_loop movflags map metadata
benchmark_format fps_mode vsync""".split()
MARKS = "color_range colorspace color_primaries color_trc".split()  # of the output: they are written, not applied
SIZES = {"qcif": "176x144", "cif": "352x288", "vga": "640x480", "svga": "800x600", "xga": "1024x768", "hd480": "852x480",
         "hd720": "1280x720", "hd1080": "1920x1080", "uhd2160": "3840x2160"}


def parse_size(text):
    m = re.fullmatch(r"(\d+)x(\d+)", SIZES.get(text, text))
    if not m or not int(m[1]) or not int(m[2]):
        raise ValueError(f"the size {text}")
    return int(m[1]), int(m[2])


def parse_command(command):
    """An ffmpeg command, as text or as arguments -> {"graph", "size", "pix_fmt"} (None: it does not say), "after": the
    filters that the output's -s and -pix_fmt are, and "flags"."""
    args = shlex.split(command) if isinstance(command, str) else list(command)
    if args and re.search(r"(^|/)ffmpeg[^/]*$", args[0]) and not args[0].startswith("-"):
        args = args[1:]
    got, before, inp, outs = {"graph": "", "size": None, "pix_fmt": None, "flags": "", "inputs": 0}, True, None, 0
    last = max((i for i, a in enumerate(args) if a == "-i"), default=0)  # what is before it is for an input
    out_fmt = out_size = simple = None
    i = 0
    while i < len(args):
        a = args[i]
        if not a.startswith("-") or a == "-":
            outs += 1
            i += 1
            continue
        name = a[1:]
        if name in SWITCHES:
            i += 1
            continue
        if i + 1 >= len(args):
            raise ValueError(f"no value for {a}")
        value = args[i + 1]
        i += 2
        before = i - 2 <= last
        if name == "i":
            got["inputs"] += 1
            inp = inp or value
        elif name in ("vf", "filter:v", "filter:v:0", "filter_complex", "lavfi"):
            if before or outs:
                raise ValueError(f"{a} is not for the output")
            if got["graph"]:
                raise ValueError("filters given twice")
            got["graph"], simple = value, name.startswith(("vf", "filter:"))
        elif name in ("s", "video_size", "s:v"):
            if before:
                if not got["inputs"]:
                    got["size"] = parse_size(value)
            else:
                out_size = parse_size(value)
        elif name == "sws_flags" and not before:
            got["flags"] = value
        elif name in MARKS and not before:
            pass
        elif name in ("pix_fmt", "pixel_format"):
            if before:
                if not got["inputs"]:
                    got["pix_fmt"] = ALIAS.get(value, value)
            else:
                out_fmt = ALIAS.get(value, value)
        elif name not in VALUES:
            raise ValueError(f"the option {a} is not known here, and may change the frames")
    if inp is None:
        raise ValueError("no input (-i)")
    if outs != 1:
        raise ValueError(f"{outs} outputs instead of one")
    m = re.search(r"(?:^|[=:])(?:s|size)=(\w+)", inp)
    if got["size"] is None and m and "=" in inp:  # a source of lavfi
        got["size"] = parse_size(m[1])
    if got["flags"] and got["graph"] and not simple:
        raise ValueError("-sws_flags with -filter_complex")
    after = [("scale", "%d:%d" % out_size)] if out_size else []
    return got | {"after": after + ([("format", out_fmt)] if out_fmt else [])}


def to_model(command, size=None, custom=False, like=STOCK, edge=(), timing=None):
    """The model of a command's filters. size: (W, H), if the command does not say. edge: see Frame."""
    c = parse_command(command)
    if c["inputs"] > 1:
        raise ValueError("more than one input: scripts/vision_run.py runs those")
    if size and c["size"] and tuple(size) != c["size"]:
        raise ValueError(f"the command's size is {c['size'][0]}x{c['size'][1]}")
    w, h = c["size"] or size or (None, None)
    return frame_model(filters(c["graph"], w, h, c["pix_fmt"], like, c["after"], c["flags"], edge=edge, timing=timing), custom)


def frame_model(frames, custom=False):
    """The model that makes a Frame, or the frames of a list."""
    frames = frames if isinstance(frames, list) else [frames]
    frame = frames[0]
    videos = [(v, Frame(*made)) for v, made in frame.inputs]  # the prefix of the planes of each, and a frame of its kind
    first = videos[0][1] if videos else frame
    for f in frames:
        f.flush()
        if (f.fmt, f.w, f.h, f.full, f.matrix) != (frame.fmt, frame.w, frame.h, frame.full, frame.matrix):
            raise ValueError("frames of different kinds one after the other")

    def ends(f, v, times):
        if f.fmt in PACKED:
            return [helper.make_tensor_value_info(_later(v, k), TensorProto.UINT8, [1, f.h, f.w, len(f.sub)]) for k in times]
        if f.fmt in vision_ffmpeg_float.FORMATS:
            return [helper.make_tensor_value_info(_later(n, k), TensorProto.FLOAT, [1, 1, *f.size(p)]) for k in times for p, n in enumerate(_names(v, len(f.sub)))]
        return [vision_onnx.image(_later(n, k), f.size(p)) for k in times for p, n in enumerate(_names(v, len(f.sub)))]
    names, nodes = [n for f in frames for n in f.names], list(frame.nodes)
    outs = [_later(n, k) for k in range(len(frames)) for n in _names("y", len(frame.sub))]
    made, new = {o for n in nodes for o in n.output}, {}
    states = [f"{STATE}{i}" for i in range(len(frame.states))]
    need, live = set(names) | {f"{s}_new" for s in states}, []
    for n in reversed(nodes):  # what a plane that is not used was made by
        if need & set(n.output):
            live.append(n)
            need |= set(n.input)
    nodes = live[::-1]
    counted = sorted({int(n.partition("@")[2] or 0) for n in need - made if n.partition("@")[0] == NUMBER})
    times = sorted({int(n.partition("@")[2] or 0) for n in need - made if n.partition("@")[0] not in (NUMBER, *states)}) or [0]
    for name, out in zip(names, outs):
        if name in made and name not in new:
            new[name] = out
        else:
            nodes.append(helper.make_node("Identity", [name], [out]))
    for n in nodes:
        n.input[:] = [new.get(i, i) for i in n.input]
        n.output[:] = [new.get(o, o) for o in n.output]
    fed = videos + [(v, Frame(*made)) for v, made, _ in frame.drawn]  # the inputs that are pictures
    for v, f in reversed(fed):
        if f.fmt in PACKED:  # [1, H, W, C] -> C planes
            c = len(f.sub)
            nodes = [n for k in times for n in (
                helper.make_node("Transpose", [_later(v, k)], [_later(f"{v}_planes", k)], perm=[0, 3, 1, 2]),
                helper.make_node("Split", [_later(f"{v}_planes", k)], [_later(n, k) for n in _names(v, c)], axis=1, num_outputs=c))] + nodes
    if frame.fmt in PACKED:
        c = len(frame.sub)
        nodes += [n for k in range(len(frames)) for n in (
            helper.make_node("Concat", outs[c * k:c * k + c], [_later("y_planes", k)], axis=1),
            helper.make_node("Transpose", [_later("y_planes", k)], [_later("y", k)], perm=[0, 2, 3, 1]))]
    numbers = [vision_onnx.image(_later(NUMBER, k), (1, 4)) for k in counted]
    kept_in = [vision_onnx.image(s, size) for s, size in zip(states, frame.states)]
    kept_out = [vision_onnx.image(f"{s}_new", size) for s, size in zip(states, frame.states)]
    images = [i for v, f in fed for i in ends(f, v, times)]
    graph = helper.make_graph(nodes, "ffmpeg", images + numbers + kept_in, ends(frame, "y", range(len(frames))) + kept_out)
    model = helper.make_model(graph, opset_imports=vision_onnx.imports(), ir_version=8)
    model = (vision_onnx.define if custom else vision_onnx.lower)(model)
    # For who runs it on frames that say what they are (tools/vision-gst). The matrix is that of ISO/IEC 23091-2, or -1 like the range
    matrix = {None: -1, "bt709": 1, "fcc": 4, "bt601": 6, "smpte240m": 7, "bt2020": 9}[frame.matrix]
    full = -1 if frame.full is None else int(frame.full)
    props = {"video": f"{first.fmt} {first.w}x{first.h} {frame.fmt} {frame.w}x{frame.h} {full} {matrix}"}
    if times != [0] or len(frames) > 1 or frame.window != Window() or frame.view or counted or states or frame.syncs:
        w = frame.window
        after = ",".join(str(f.window.after) for f in frames)
        props["window"] = f"frames={','.join(map(str, times))} first={w.first} step={w.step} after={after} late={w.late} full={int(w.full)} least={w.least} end={w.end}"
        if frame.edges:
            props["window"] += f" edges={','.join(sorted(frame.edges))}"
        if frame.view:
            props["window"] += f" view={';'.join(frame.view)}"
        if counted:
            props["window"] += f" numbered={','.join(map(str, counted))}"
        if states:
            props["window"] += f" state={len(states)}"
        if len(videos) > 1:
            props["window"] += f" sync={':'.join(map(str, frame.syncs[0]))}"
    if frame.drawn:
        props["drawn"] = json.dumps([said for _, _, said in frame.drawn])
    helper.set_model_props(model, props)
    if frame.reports:
        helper.set_model_props(model, {p.key: p.value for p in model.metadata_props} | {"report": json.dumps(frame.reports)})
    return model


def drawn(model):
    """For each source of the model that moves, in the order of its inputs (they are behind those of the videos): an endless
    iterator of its frames from frame 0 on, each a list of arrays as the model reads them."""
    said = json.loads(next((p.value for p in model.metadata_props if p.key == "drawn"), "[]"))

    def frames(name, args, fmt):
        draw = vision_ffmpeg_moving.picture(name, args, fmt, FORMATS[fmt], parse_size)[4]
        for planes in draw():
            yield [np.stack(planes, -1)] if fmt in PACKED else [np.ascontiguousarray(p) for p in planes]
    return [frames(*s) for s in said]


def _later(name, k):
    return f"{name}@{k}" if k else name


def window(model):
    """The property `window` of a model as {name: numbers}; edges: names."""
    text = next((p.value for p in model.metadata_props if p.key == "window"), "frames=0 first=0 step=1 after=0 late=0 full=0 least=1 end=1")
    words = {"edges": lambda v: v.split(","), "view": lambda v: v.split(";"), "sync": lambda v: v.split(":")}
    return {"edges": [], "view": [], "numbered": [], "state": [0], "sync": []} | {k: words.get(k, lambda v: [int(x) for x in v.split(",")])(v) for k, v in (p.split("=") for p in text.split())}


def _lfg(seed, n, size):
    """The frames that vf_random.c answers of n, one after the other: it keeps `size` of them and answers the one that av_lfg_get
    picks, in whose place the next one goes; at the end it answers what it has from the last place to the first."""
    state, tmp = [0] * 64, bytes(16)
    for i in range(8, 64, 4):
        tmp = hashlib.md5(seed.to_bytes(4, "little") + bytes([i]) + tmp[5:]).digest()
        state[i:i + 4] = (int.from_bytes(tmp[k:k + 4], "little") for k in (0, 4, 8, 12))
    kept, out = list(range(min(n, size))), []
    for i, frame in enumerate(range(size, n)):
        state[i & 63] = (state[(i - 24) & 63] + state[(i - 55) & 63]) & 0xffffffff
        at = state[i & 63] % size
        out.append(kept[at])
        kept[at] = frame
    return out + kept[::-1]


def _view(op, get):
    """get(i) -> (the number of frame i of a video, None), or (None, how many frames there are) if there is no frame i. The same
    for the video that the operation `op` of Frame.reorder makes of it."""
    name, *args = op.split(":")

    def length():
        return get(1 << 62)[1]
    if name == "trim":
        first, end = (int(v) for v in args)

        def trim(i):
            if i < end - first:
                got = get(first + i)
                if got[1] is None:
                    return got
            return None, max(0, min(length(), end) - first)
        return trim
    if name == "tpad":
        before, after = (int(v) for v in args)

        def tpad(i):
            if i < before:
                return get(0)
            got = get(i - before)
            if got[1] is None:
                return got
            n = got[1]
            if n and i < before + n + after:
                return get(n - 1)
            return None, before + n + after if n else 0
        return tpad
    if name == "loop":
        times, size, first = (int(v) for v in args)

        def loop(i):
            if i < first:
                return get(i)
            last = get(first + size - 1)
            kept = size if last[1] is None else max(0, last[1] - first)
            if not kept:
                return get(i)
            if i - first < kept * (times + 1):
                return get(first + (i - first) % kept)
            got = get(i - kept * times)
            return got if got[1] is None else (None, got[1] + kept * times)
        return loop
    if name == "freeze":  # frames first..last are frame `source`
        first, last, source = (int(v) for v in args)

        def freeze(i):
            got = get(i)
            if not first <= i:
                return got
            taken = get(source)
            if taken[1] is not None and first <= last:  # there is no such frame: the video ends where it is wanted
                if taken[1] > first:
                    return None, first
                return got
            return taken if i <= last and got[1] is None else got
        return freeze
    if name == "fps":
        def fps(i):
            a, b = int(args[0]), int(args[1])
            want = _fps_source(a, b, args[2], i)
            got = get(want)
            if got[1] is None:
                return got
            n = got[1]
            count = _rounded(n * a, b, args[3]) if n else 0
            return get(n - 1) if i < count else (None, count)
        return fps
    if name == "setpts":
        return get
    if name == "select":
        head, period = int(args[0]), int(args[1])
        prefix, rest = ([int(v) for v in a.split(".") if v] for a in args[2:])

        def select(i):
            want = None
            if i < len(prefix):
                want = prefix[i]
            elif rest:
                turns, k = divmod(i - len(prefix), len(rest))
                want = head + turns * period + rest[k]
            if want is not None:
                got = get(want)
                if got[1] is None:
                    return got
            n = length()
            return None, sum(v < n for v in prefix) + sum(max(0, -((head + v - n) // period)) for v in rest)
        return select
    if name == "reverse":
        def reverse(i):
            n = length()
            return get(n - 1 - i) if i < n else (None, n)
        return reverse
    assert name == "random", name
    seed, size = (int(v) for v in args)
    made = []

    def shuffled(i):
        if not made:
            made.append(_lfg(seed, length(), size))
        return get(made[0][i]) if i < len(made[0]) else (None, len(made[0]))
    return shuffled


def _rounded(a, b, how):
    """a / b rounded to a whole number, both from 0 on: down, up, or near, with halves up."""
    return (2 * a + b) // (2 * b) if how == "near" else (a + (b - 1) * (how == "up")) // b


def _fps_source(a, b, how, i):
    """The last frame whose number times a / b is rounded to i or less."""
    if how == "near":
        return -(-(2 * i + 1) * b // (2 * a)) - 1
    return i * b // a if how == "up" else -(-(i + 1) * b // a) - 1


class _Source:
    """The frames of the video for scripts/vision_filters_content.py."""

    def __init__(self, get, frames, release):
        self.get, self.planes, self.done = get, frames, release

    def there(self, j):
        return self.get(j)[1] is None


def _content(name, args, video):
    made, kept = vision_filters_content.chosen(name, video, args), []

    def get(i):
        while len(kept) <= i:
            j = next(made, None)
            if j is None:
                return None, len(kept)
            kept.append(j)
        return kept[i], None
    return get


def view_of(ops, have, frames=None, release=lambda j: None):
    """For the operations of Frame.reorder on a video that `have` is of (see groups): (that function for the video they make,
    the number that its frame i has in the video)."""
    def get(i):
        n = have(i)
        return (i, None) if n > i else (None, n)
    for k, op in enumerate(ops):
        name, *args = op.split(":")
        if name in vision_filters_content.NAMES:
            if k or frames is None:
                raise ValueError(f"{name}: it needs the frames, which are not here")
            get = _content(name, args, _Source(get, frames, release))
        else:
            get = _view(op, get)
        get = functools.lru_cache(maxsize=None)(get)

    def has(i):
        got = get(i)
        return i + 1 if got[1] is None else got[1]
    return has, lambda i: get(i)[0]


def keeps(ops, i):
    """The first frame of the video that the frames from i on of what `ops` make of it may be."""
    for op in reversed(ops):
        name, *args = op.split(":")
        if name == "trim":
            i += int(args[0])
        elif name == "tpad":
            i = max(0, i - int(args[0]))
        elif name == "freeze":
            i = min(i, int(args[2]))
        elif name == "fps":
            a, b = int(args[0]), int(args[1])
            i = max(0, _fps_source(a, b, args[2], i) - b // a - 2)  # the last frame may be taken again
        elif name not in ("select", "setpts", *vision_filters_content.NAMES):  # they go back: all are kept
            return 0
    return i  # a frame that select keeps does not come before its number there


class Numbers(list):
    """The frames of the video that a run takes; counted: the further inputs of the model, which say their numbers."""
    counted = ()


def groups(model, have, frames=None, release=lambda j: None):
    """How a model runs over a video, for each run: (the numbers of its input frames, how many of its results there are, its edges
    among those that the property names). have: the number of frames, or a function of i that says how many of the first i + 1
    frames there are. So a video can be read on the way: only frames that `have` was asked for are used. frames(j): the planes
    of frame j, for the filters that keep frames by what is in them, which call release(j) for those that they drop."""
    if isinstance(have, int):
        have = functools.partial(lambda n, i: min(n, i + 1), have)
    w = window(model)
    first, step, full, least, end = (w[k][0] for k in ("first", "step", "full", "least", "end"))
    source = int
    if w["view"]:
        have, source = view_of(w["view"], have, frames, release)
    n = have(least - 1)
    if 0 < n < least:
        raise ValueError(f"{n} frames: the filters want {least} or more")
    t = first
    while n:
        there = [have(t + a) > t + a for a in w["after"]]
        count = there.index(False) if False in there else len(there)
        if not count:
            if full and have(t) > t:
                raise ValueError("the last frames make no whole group")
            return
        at = [(max(t + k, 0), have(max(t + k, 0))) for k in w["frames"]]
        edges = [e for e in w["edges"] if (t == first if e == "first" else have(t + step + w["after"][0]) <= t + step + w["after"][0])]
        numbers = Numbers(source(i if i < n else n - end) for i, n in at)
        if w["numbered"]:
            counted = [(max(t + k, 0), have(max(t + k, 0))) for k in w["numbered"]]
            numbers.counted = [np.frombuffer(int(i if i < n else n - end).to_bytes(4, "little"), np.uint8).reshape(1, 4) for i, n in counted]
        yield numbers, count, edges
        t += step


def probe(ffmpeg="ffmpeg"):
    """(border, whether rdiv is read) of `convolution` in this ffmpeg, and whether `huesaturation` with lightness=1 weighs red by rw,
    not by gw, and whether `bwdif` takes the frame alone at the ends of a video only where it has three rows above and below:
    builds of one version differ in all four. Whether `geq` reads the last column and row where 6.1.1 takes those before them, and whether it
    keeps a minus before lerp, gauss and squish."""
    def run(row, matrix):
        x = np.tile(np.array(row, dtype=np.uint8), (8, 1))
        cmd = [ffmpeg, "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{len(row)}x8", "-i", "-", "-vf",
               f"convolution={matrix}", "-pix_fmt", "gray", "-f", "rawvideo", "-"]
        got = subprocess.run(cmd, input=x.tobytes(), capture_output=True, check=True).stdout
        return np.frombuffer(got, np.uint8).reshape(x.shape)[4]
    edge = run(range(20), "0m='0 0 0 0 0 1 0 0 0'")[19]
    if edge not in (18, 19):
        raise ValueError(f"{ffmpeg} has unknown edges in convolution")
    # nothing, if it was built without the filter
    turned = subprocess.run([ffmpeg, "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", "1x1", "-i", "-", "-vf", "huesaturation=50:lightness=1:rw=.8:gw=.1:bw=.1",
                             "-f", "rawvideo", "-"], input=bytes([200, 50, 20]), capture_output=True).stdout
    # row 1 of the first frame, whose other rows are 0. Alone it would be 0 too
    row = bytes(8) + bytes([90] * 8) + bytes(8 * 14)
    ends = subprocess.run([ffmpeg, "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", "8x16", "-i", "-", "-vf", "bwdif=0:tff", "-f", "rawvideo", "-"],
                          input=2 * row, capture_output=True).stdout
    def geq(e):
        return subprocess.run([ffmpeg, "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", "4x4", "-i", "-", "-vf", f"geq={e}", "-f", "rawvideo", "-"],
                              input=bytes(range(0, 160, 10)), capture_output=True).stdout[-1:]
    return ("ffmpeg" if edge == 19 else "reflect101",
            int(run([100] * 20, "0m='0 0 0 0 1 1 0 0 0':0rdiv=0.25")[4]) == 50, turned == bytes([191, 126, 17]), ends[8:9] not in (b"", b"\0"), geq("'p(X,Y)'") == bytes([150]),
            geq("'9-lerp(2,4,.5)'") == bytes([6]))


def synced(model, have):
    """As `groups`, for a model of several videos: have[k](i) says how many of the first i + 1 frames of video k there are.
    For each run: ([(video, number of its frame), ...], 1, []). The model's inputs are the planes of each, one video after the
    other, and then the numbers. The property's sync: "longest", "shortest", "first", "concat", "xfade:s:e" (the first frame
    of the transition and its last), "main" (longest, the first one not ending first) and "freeze:first:last:replace"."""
    kind, *at = window(model)["sync"]
    at = [int(v) for v in at]
    inputs = len(have)

    def there(k, i):
        return have[k](i) > i

    def run(numbers, n=None):
        got = Numbers(enumerate(numbers))
        if n is not None:
            got.counted = [np.frombuffer(int(n).to_bytes(4, "little"), np.uint8).reshape(1, 4)]
        return got, 1, []
    for k in range(inputs):
        if not there(k, 0):
            raise ValueError(f"the video of input {k} has no frame")
    if kind == "main":
        for i in itertools.count():
            if not any(there(k, i) for k in range(inputs)):
                return
            if not there(0, i):  # premultiply.c then ends after one frame more
                raise ValueError("premultiply: the first video ends before the second")
            yield run([min(i, have[k](i) - 1) for k in range(inputs)])
    elif kind in ("longest", "shortest", "first"):
        done = {"longest": lambda i: not any(there(k, i) for k in range(inputs)), "shortest": lambda i: not all(there(k, i) for k in range(inputs)),
                "first": lambda i: not there(0, i)}[kind]
        for i in itertools.count():
            if done(i):
                return
            yield run([min(i, have[k](i) - 1) for k in range(inputs)])
    elif kind == "xfade":
        first, last = at
        for i in itertools.count():
            if i < first:
                if not there(0, i):
                    raise ValueError("xfade: the first video ends before the transition begins")
                yield run([i, 0], i)
                continue
            if i == first and not there(0, i):
                raise ValueError("xfade: the first video ends before the transition begins")
            if not there(1, i - first):
                return
            faded = i <= last and there(0, i)
            yield run([i if faded else have[0](i) - 1, i - first], i if faded else last + 1)
    elif kind == "concat":
        if not there(0, 1):
            raise ValueError("concat: a first video of one frame, whose second would begin at the same time")
        for i in itertools.count():
            if there(0, i):
                yield run([i, 0], 0)
                continue
            ended = have[0](i)
            if not there(1, i - ended):
                return
            yield run([ended - 1, i - ended], 1)
    else:
        assert kind == "freeze"
        first, last, replace = at
        if not there(1, replace):
            raise ValueError(f"freezeframes: the second video has no frame {replace}")
        for i in itertools.count():
            if not there(0, i):
                return
            yield run([i, replace], int(first <= i <= last))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", metavar="OUT.onnx", required=True)
    ap.add_argument("--size", metavar="WxH")
    ap.add_argument("--custom", action="store_true")
    ap.add_argument("--like", metavar="FFMPEG")
    ap.add_argument("command", nargs="+", help="the command, as one argument or after --")
    a = ap.parse_args()
    try:
        like = probe(a.like) if a.like else STOCK
        model = to_model(a.command[0] if len(a.command) == 1 else a.command, a.size and parse_size(a.size), a.custom, like)
    except ValueError as e:
        sys.exit("vision_ffmpeg: %s" % e)
    if a.o.endswith(".so"):
        import vision_host
        return vision_host.build(vision_host.render(model), a.o)
    with open(a.o, "wb") as f:
        f.write(model.SerializeToString())


if __name__ == "__main__":
    main()
