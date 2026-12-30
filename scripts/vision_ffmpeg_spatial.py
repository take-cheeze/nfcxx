"""ffmpeg's deblock: its options, as the operator of scripts/vision_filters_spatial.py."""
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


FILTERS = {
    "deblock": ((*PLANAR, *YUVA, "gbrap"), ["filter", "block", "alpha", "beta", "gamma", "delta", "planes"], one(_deblock)),
}
