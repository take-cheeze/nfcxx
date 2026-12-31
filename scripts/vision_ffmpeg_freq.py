"""The options of the filters of scripts/vision_filters_freq.py. FILTERS is as in scripts/vision_ffmpeg_filters.py."""
import math

import numpy as np

from vision_ffmpeg_filters import ALPHA, PLANAR, YUVA, _alike, _both, _float, _int, one
from vision_ffmpeg_text import Expression

f32 = np.float32
_TRUNCATED = (*PLANAR, *YUVA, "gbrap")


def _choice(o, key, default, names):
    v = o.get(key, default)
    if v not in names:
        raise ValueError(f"{key} is {v}, not one of {', '.join(names)}")
    return names[v]


def _planes(f, o):
    mask = _int(o, "planes", 7, 0, 15)
    return [p for p in range(len(f.sub)) if mask >> p & 1]


def _fftdnoiz(f, o):
    block, overlap = _int(o, "block", 32, 8, 256), _float(o, "overlap", 0.5, 0.2, 0.8)
    if block & block - 1:
        raise ValueError("fftdnoiz: a block size that is not a power of 2")
    over = int(np.rint(f32(block) * f32(overlap)))
    if _int(o, "prev", 0, 0, 1) or _int(o, "next", 0, 0, 1):
        raise ValueError("fftdnoiz: prev and next are not supported")
    if o.get("window", "hanning") not in ("hanning", "hann"):
        raise ValueError("fftdnoiz: only the hanning window")
    sigma, amount = float(f32(_float(o, "sigma", 1, 0, 100))), float(f32(_float(o, "amount", 1, 0.01, 1)))
    hard = _choice(o, "method", "wiener", {"wiener": 0, "0": 0, "hard": 1, "1": 1})
    for p in _planes(f, o):
        h, w = f.size(p)
        step, half = block - over, over // 2
        if w <= (w + step - 1) // step * step - step + half or w < block or h < block:
            raise ValueError("fftdnoiz: a plane whose last blocks ffmpeg would read past")
        f.on([p], "fftdnoiz", sigma=sigma, amount=amount, block=block, overlap=over, hard=hard)


def _fftfilt(f, o):
    if o.get("eval", "init") not in ("init", "0"):
        raise ValueError("fftfilt: eval=frame is not supported")
    dc = [_int(o, k, 0, 0, 1000) for k in ("dc_Y", "dc_U", "dc_V")]
    weight = [o.get(k) for k in ("weight_Y", "weight_U", "weight_V")]
    weight[0] = weight[0] or "1"
    if not dc[1] and not dc[2]:
        dc[1] = dc[2] = dc[0]
    else:
        dc[1], dc[2] = dc[1] or dc[2], dc[2] or dc[1]
    if not weight[1] and not weight[2]:
        weight[1] = weight[2] = weight[0]
    else:
        weight[1], weight[2] = weight[1] or weight[2], weight[2] or weight[1]
    for text in weight:
        e = Expression(text, ("X", "Y", "W", "H", "WS", "HS", "N"))
        if "N" in e.used:
            raise ValueError("fftfilt: a weight that depends on the frame's number")
    for p in range(len(f.sub)):
        h, w = f.size(p)
        if w * h > 1 << 22 or w < 2 or h < 2:
            raise ValueError("fftfilt: a plane of this size")
        f.on([p], "fftfilt", weight=weight[p], dc=dc[p])


def _even(f, name, p):
    h, w = f.size(p)
    if w % 2 or h % 2 or max(w, h) < 2 or max(w, h) > 2048:
        raise ValueError(f"{name}: planes of {w}x{h}; only of even sizes to 2048")


def _convolve(fs, o):
    _alike(fs)
    if o.get("impulse", "all") not in ("all", "1"):
        raise ValueError("convolve: only impulse=all")
    noise = float(f32(_float(o, "noise", 0.0000001, 0, 1)))
    for p in _planes(fs[0], o):
        _even(fs[0], "convolve", p)
        _both(fs, "convolve", p, noise=noise)
    return fs[0]


def _xcorrelate(fs, o):
    a, b = fs[0], fs[1]
    _alike(fs, False)
    if not (b.w < a.w and b.h < a.h):
        raise ValueError("xcorrelate: ffmpeg wants a second input that is narrower and lower than the first")
    if o.get("secondary", "all") not in ("all", "1"):
        raise ValueError("xcorrelate: only secondary=all")
    for p in _planes(a, o):
        if max(a.size(p)) < 2 or max(a.size(p)) > 2048:
            raise ValueError("xcorrelate: a plane of this size")
        _both(fs, "xcorrelate", p)
    return a


FILTERS = {
    "fftdnoiz": ((*PLANAR, *YUVA, "gbrap"), ["sigma", "amount", "block", "overlap", "method", "prev", "next", "planes", "window"], one(_fftdnoiz)),
    "fftfilt": (("gray", "yuv420p", "yuv422p", "yuv444p"), ["dc_Y", "dc_U", "dc_V", "weight_Y", "weight_U", "weight_V", "eval"], one(_fftfilt)),
    "convolve": (_TRUNCATED, ["planes", "impulse", "noise"], _convolve),
    "xcorrelate": (_TRUNCATED, ["planes", "secondary"], _xcorrelate),
}
