"""ffmpeg's deblock, bilateral and dblur: their options, as the operator of scripts/vision_filters_spatial.py."""
import numpy as np

from vision_ffmpeg_filters import PLANAR, YUVA, _choice, _float, _int, _planes, one

f32 = np.float32


def _deblock(f, o):
    weak = _choice(o, "filter", "strong", {"weak": True, "strong": False, "0": True, "1": False})
    block = _int(o, "block", 8, 4, 512)
    # floats of the options times the largest pixel, cut to an int
    thresholds = [int(f32(_float(o, k, d, 0, 1)) * f32(255)) for k, d in (("alpha", .098), ("beta", .05), ("gamma", .05), ("delta", .05))]
    if block < (4 if weak else 6):
        raise ValueError(f"deblock: with block={block} an edge's pixels are those of the next one too")
    for p in _planes(o, f):
        h, w = f.size(p)
        over = w % block
        if w > block and over and over < (2 if weak else 3):
            raise ValueError(f"deblock: a plane {w} wide, whose last edge takes pixels from beyond the frame")
        f.on([p], "deblock", block=block, weak=int(weak), thresholds=thresholds)


def _bilateral(f, o):
    sigma_s, sigma_r = _float(o, "sigmaS", .1, 0, 512), _float(o, "sigmaR", .1, 0, 1)
    if f32(sigma_r) == 0:
        raise ValueError("bilateral: with sigmaR=0 the C code's table begins with a NaN")
    bits = _int(o, "planes", 1, 0, 15)
    for p in range(len(f.sub)):
        if bits >> p & 1:
            f.on([p], "bilateral", sigmaS=float(f32(sigma_s)), sigmaR=float(f32(sigma_r)))


def _dblur(f, o):
    angle, radius = _float(o, "angle", 45, 0, 360), _float(o, "radius", 5, 0, 8192)
    for p in _planes(o, f):
        f.on([p], "dblur", angle=float(f32(angle)), radius=float(f32(radius)))


FILTERS = {
    "bilateral": ((*PLANAR, *YUVA, "gbrap"), ["sigmaS", "sigmaR", "planes"], one(_bilateral)),
    "dblur": ((*PLANAR, *YUVA, "gbrap"), ["angle", "radius", "planes"], one(_dblur)),
    "deblock": ((*PLANAR, *YUVA, "gbrap"), ["filter", "block", "alpha", "beta", "gamma", "delta", "planes"], one(_deblock)),
}
