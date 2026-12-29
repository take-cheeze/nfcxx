"""The filters of ffmpeg 6.1.1 on float planar RGB (gbrpf32le) frames, as standard ONNX operators on float32 images.

Each node is what one operation of the C code of the filter does, in its order and its type, so that the same bits come out,
NaNs and infinities of the frames too (except which of two NaNs a sum keeps). ffmpeg's x86 build fuses no product and sum here, and has no
assembly for these filters. scripts/uopgen/targets/host_float.rb makes C of them. What needs the maths library's functions
(pow, log, exp) is refused: it would not be the same in ONNX Runtime.
"""
import ctypes
import ctypes.util
import math

import numpy as np
from onnx import TensorProto, helper, numpy_helper

from vision_ffmpeg_text import number, options

FORMATS = ("gbrpf32le",)
_libm = ctypes.CDLL(ctypes.util.find_library("m"))
_libm.exp2f.restype, _libm.exp2f.argtypes = ctypes.c_float, [ctypes.c_float]
F = np.float32


class _Graph:
    """Nodes added to a Frame."""

    def __init__(self, f):
        self.f = f

    def op(self, op, *ins, **attrs):
        out = self.f._name()
        self.f.nodes.append(helper.make_node(op, list(ins), [out], **attrs))
        return out

    def const(self, value, dtype=np.float32):
        return self.op("Constant", value=numpy_helper.from_array(np.asarray(value, dtype=dtype)))

    def double(self, v):
        return self.op("Cast", v, to=TensorProto.DOUBLE)

    def float(self, v):
        return self.op("Cast", v, to=TensorProto.FLOAT)

    def max(self, a, b):
        """FFMAX: a > b ? a : b, so b where one of them is a NaN"""
        return self.op("Where", self.op("Greater", a, b), a, b)


def _float(o, key, default, lo, hi):
    v = number(o.get(key, str(default)))
    if not lo <= v <= hi:
        raise ValueError(f"{key} is {v:g}, not from {lo} to {hi}")
    return v


def _exposure(f, args):
    o = options("exposure", args, ["exposure", "black"])
    exposure, black = (F(_float(o, k, 0, lo, hi)) for k, lo, hi in (("exposure", -3, 3), ("black", -1, 1)))
    diff = abs(F(_libm.exp2f(-exposure)) - black)
    scale = F(1) / (diff if diff > 0 else F(1) / F(1024))
    g = _Graph(f)
    black, scale = g.const(black), g.const(scale)
    f.names = [g.op("Mul", g.op("Sub", n, black), scale) for n in f.names]


_MIXER = [a + b for a in "rgba" for b in "rgba"]


def _colorchannelmixer(f, args):
    o = options("colorchannelmixer", args, [*_MIXER, "pc", "pa"])
    if o.get("pc", "none") not in ("none", "0") or _float(o, "pa", 0, 0, 1) != 0:
        raise ValueError("pc is not supported")
    gain = {k: float(_float(o, k, int(k[0] == k[1]), -2, 2)) for k in _MIXER}
    g = _Graph(f)
    planes = {c: g.double(f.names[f.comps.index(c)]) for c in "rgb"}
    names = list(f.names)
    for a in "rgb":  # rr*r + rg*g + rb*b in double (the source adds a 0 where an alpha would be; ffmpeg's build drops it, -0 stays)
        products = [g.op("Mul", g.const(gain[a + b], np.float64), planes[b]) for b in "rgb"]
        names[f.comps.index(a)] = g.float(g.op("Add", g.op("Add", products[0], products[1]), products[2]))
    f.names = names


_LEVELS = [f"{c}{io}{m}" for io, m in (("i", "min"), ("i", "max"), ("o", "min"), ("o", "max")) for c in "rgba"]


def _colorlevels(f, args):
    o = options("colorlevels", args, [*_LEVELS, "preserve"])
    if o.get("preserve", "none") not in ("none", "0"):
        raise ValueError("preserve is not supported")
    g, names = _Graph(f), list(f.names)
    for c in "rgb":
        imin, imax, omin, omax = (F(_float(o, c + k, d, -1 if k[0] == "i" else 0, 1)) for k, d in (("imin", 0), ("imax", 1), ("omin", 0), ("omax", 1)))
        if imin < 0 or imax < 0:
            raise ValueError("levels that are measured from each frame")
        if imin == imax:
            raise ValueError(f"{c}: the input's black and white point are the same")
        coeff = F(np.float64(omax - omin) / np.float64(imax - imin))
        k = f.comps.index(c)
        names[k] = g.op("Add", g.op("Mul", g.op("Sub", names[k], g.const(imin)), g.const(coeff)), g.const(omin))
    f.names = names


_CURVES = {"none": 0, "linear": 1, "gamma": 2, "clip": 3, "reinhard": 4, "hable": 5, "mobius": 6}


def _tonemap(f, args):
    o = options("tonemap", args, ["tonemap", "param", "desat", "peak"])
    name = o.get("tonemap", "none")
    name = next((k for k, v in _CURVES.items() if name in (k, str(v))), None)
    if name is None:
        raise ValueError(f"tonemap is {o['tonemap']}")
    if name == "gamma":
        raise ValueError("tonemap=gamma needs the maths library's pow")
    param = number(o["param"]) if "param" in o else math.nan
    if "param" in o and not param >= 2.2250738585072014e-308:
        raise ValueError("param is positive")
    # ffmpeg takes the colours' weights of the frames' matrix for desat; for frames that have none it does not desaturate
    if _float(o, "desat", 2, 0, math.inf) > 0 and f.matrix is not None:
        raise ValueError("desat of frames that have a matrix is not supported: give desat=0")
    peak = float(_float(o, "peak", 0, 0, math.inf)) or 10.0  # ff_determine_signal_peak of untagged frames
    if name == "mobius" and math.isnan(param):
        param = float(F(0.3))
    elif name == "reinhard" and not math.isnan(param):
        param = (1.0 - param) / param  # in double
    if math.isnan(param):
        param = 1.0

    g = _Graph(f)
    planes = {c: f.names[f.comps.index(c)] for c in "rgb"}
    brightest = g.max(g.max(planes["r"], planes["g"]), planes["b"])
    wide, least = g.double(brightest), g.const(1e-6, np.float64)
    orig = g.float(g.max(wide, least))
    sig = orig
    if name == "linear":
        sig = g.float(g.op("Div", g.op("Mul", g.double(sig), g.const(param, np.float64)), g.const(peak, np.float64)))
    elif name == "clip":
        x = g.float(g.op("Mul", g.double(sig), g.const(param, np.float64)))
        zero, one = g.const(0), g.const(1)
        x = g.max(x, zero)  # maxss, then minss: av_clipf of x86
        sig = g.op("Where", g.op("Less", x, one), x, one)
    elif name == "hable":
        a, b, c, d, e, k = (F(v) for v in (0.15, 0.50, 0.10, 0.20, 0.02, 0.30))

        def hable(x):
            top = g.op("Add", g.op("Mul", x, g.op("Add", g.op("Mul", x, g.const(a)), g.const(b * c))), g.const(d * e))
            bottom = g.op("Add", g.op("Mul", x, g.op("Add", g.op("Mul", x, g.const(a)), g.const(b))), g.const(d * k))
            return g.op("Sub", g.op("Div", top, bottom), g.const(e / k))
        sig = g.op("Div", hable(sig), hable(g.const(F(peak))))
    elif name == "reinhard":
        p = g.const(param, np.float64)
        s = g.double(sig)
        top = g.op("Mul", g.op("Div", s, g.op("Add", s, p)), g.const(peak + param, np.float64))
        sig = g.float(g.op("Div", top, g.const(peak, np.float64)))
    elif name == "mobius":
        j, two = F(param), F(2)
        with np.errstate(all="ignore"):
            a = F(np.float64(-j * j) * np.float64(peak - 1.0) / (np.float64(j * j - two * j) + peak))
            over = max(peak - 1.0, 1e-6)
            b = F((np.float64(j * j) - np.float64(two * j) * peak + peak) / over)
            scale = (b * b + two * b * j + j * j) / (b - a)
        mapped = g.op("Div", g.op("Mul", g.const(scale), g.op("Add", sig, g.const(a))), g.op("Add", sig, g.const(b)))
        sig = g.op("Where", g.op("LessOrEqual", sig, g.const(j)), sig, mapped)
    ratio = g.op("Div", sig, orig)
    f.names = [g.op("Mul", n, ratio) for n in f.names]


def _multiply(f, args, factor):
    """src * ((factor + offset) * scale); a plane that is not asked for is the factor's (not the source's)."""
    o = options("multiply", args, ["scale", "offset", "planes"])
    scale, offset = F(_float(o, "scale", 1, 0, 9)), F(_float(o, "offset", 0.5, -1, 1))
    named = {"0xF": 15, "0xf": 15}.get(o.get("planes", "0xF"), o.get("planes", "0xF"))
    planes = int(named) if str(named).isdigit() else -1
    if not 0 <= planes <= 15:
        raise ValueError(f"planes is {o['planes']}")
    if (factor.fmt, factor.w, factor.h) != (f.fmt, f.w, f.h):
        raise ValueError("multiply: two videos of one size")
    f.flush()
    factor.flush()
    g, names = _Graph(f), list(f.names)
    for p, c in enumerate("gbr"):  # ffmpeg's plane p
        k = f.comps.index(c)
        ref = factor.names[factor.comps.index(c)]
        if planes >> p & 1:
            names[k] = g.op("Mul", names[k], g.op("Mul", g.op("Add", ref, g.const(offset)), g.const(scale)))
        else:
            names[k] = ref
    f.names = names


FILTERS = {"multiply": _multiply, "exposure": _exposure, "colorchannelmixer": _colorchannelmixer, "colorlevels": _colorlevels, "tonemap": _tonemap}
