"""OpenCV's cvtColor, resize and inRange on 8-bit planes, in exact integer arithmetic (scripts/vision_ints.py).

The formulas are those of modules/imgproc of OpenCV 5.1; 4.x has the same. What OpenCV computes in floating point, whose
result depends on the build and the processor (INTER_CUBIC, INTER_LANCZOS4, INTER_AREA with broken factors, HSV to BGR), is refused.
"""
import math

import numpy as np

F = np.float32

# --- Colours. Every formula was compared with cv2 on all 2^24 colours (front.py opencv).

_FORWARD = {"YCrCb": (("r", 11682), ("b", 9241)), "YUV": (("b", 8061), ("r", 14369))}
# (u, v) -> b, g, r, as shifts of 14 bits. u is the difference of blue, v that of red
_BACK = {"YCrCb": (29049, -5636, -11698, 22987), "YUV": (33292, -6472, -9519, 18678)}


def _round(g, v, s):
    return g.shr(g.add(v, 1 << (s - 1)), s)


def _gray(g, b, gr, r):
    return g.shr(g.sum([(b, 3735), (gr, 19235), (r, 9798)], 1 << 14), 15)


def _forward(space):
    def f(g, b, gr, r):
        y = g.shr(g.sum([(b, 1868), (gr, 9617), (r, 4899)], 1 << 13), 14)
        of = {"b": b, "r": r}
        return [y, *(g.clamp(g.shr(g.add(g.mul(g.sub(of[c], y), k), (128 << 14) + (1 << 13)), 14)) for c, k in _FORWARD[space])]
    return f


def _back(space):
    kb, gu, gv, kr = _BACK[space]

    def f(g, y, a, b):
        u, v = (b, a) if space == "YCrCb" else (a, b)
        blue = _round(g, g.sum([(u, kb)], -128 * kb), 14)
        green = _round(g, g.sum([(u, gu), (v, gv)], -128 * (gu + gv)), 14)
        red = _round(g, g.sum([(v, kr)], -128 * kr), 14)
        return [g.clamp(g.add(y, d)) for d in (blue, green, red)]
    return f


def _hsv(hrange):
    def f(g, b, gr, r):
        sdiv = [0] + [round((255 << 12) / i) for i in range(1, 256)]
        hdiv = [0] + [round((hrange << 12) / (6. * i)) for i in range(1, 256)]
        v = g.max(b, g.max(gr, r))
        diff = g.clamp(g.sub(v, g.min(b, g.min(gr, r))))  # never negative, but a table asks for the proof
        s = g.clamp(_round(g, g.mul(diff, g.table(sdiv, v)), 12))
        two, four = g.mul(diff, 2), g.mul(diff, 4)
        h = g.where("Equal", v, r, g.sub(gr, b), g.where("Equal", v, gr, g.add(g.sub(b, r), two), g.add(g.sub(r, gr), four)))
        h = _round(g, g.mul(h, g.table(hdiv, diff)), 12)
        return [g.clamp(g.add(h, g.where("Greater", h, -1, 0, hrange))), s, v]
    return f


def _swap(f):
    return lambda g, r, gr, b: f(g, b, gr, r)


def _rgb(f):
    return lambda g, *a: f(g, *a)[::-1]


COLOURS = {"BGR2GRAY": lambda *a: [_gray(*a)], "RGB2GRAY": _swap(lambda *a: [_gray(*a)]), "GRAY2BGR": lambda g, y: [y, y, y],
           "BGR2RGB": lambda g, b, gr, r: [r, gr, b], "BGR2HSV": _hsv(180), "RGB2HSV": _swap(_hsv(180)),
           "BGR2HSV_FULL": _hsv(256), "RGB2HSV_FULL": _swap(_hsv(256))}
for _s in ("YCrCb", "YUV"):
    COLOURS |= {f"BGR2{_s}": _forward(_s), f"RGB2{_s}": _swap(_forward(_s)), f"{_s}2BGR": _back(_s), f"{_s}2RGB": _rgb(_back(_s))}


def cvt_color(g, planes, a):
    if a["code"] not in COLOURS:
        raise ValueError(f"the colour conversion {a['code']} is not supported (there are {', '.join(COLOURS)})")
    if len(planes) != (1 if a["code"].startswith("GRAY") else 3):
        raise ValueError(f"{a['code']} of {len(planes)} channels")
    return COLOURS[a["code"]](g, *planes)


def in_range(g, planes, a):
    lo, hi = a["lowerb"], a["upperb"]
    if not len(lo) == len(hi) == len(planes):
        raise ValueError("inRange has a bound for each channel")
    out = None
    for v, low, high in zip(planes, lo, hi):
        t = [255 if low <= i <= high else 0 for i in range(256)]
        one = g.table(t, v)
        out = one if out is None else g.min(out, one)
    return [out]


# --- resize. For each row or column of the result: the ones of the source that it reads, and their weights

def _nearest(s, d):
    scale = 1. / (d / s)
    return [int(min(i * scale, s - 1)) for i in range(d)]


def _nearest_exact(s, d):
    scale = s / d
    f, out = scale * .5, []
    for _ in range(d):
        out.append(min(math.floor(f), s - 1))
        f += scale
    return out


def _linear(s, d, kind, rows):
    """Weights of 11 bits. Beyond the edge the columns drop the fraction, and the rows read the same row twice."""
    inv = d / s
    scale, at, weights = 1. / inv, [], []
    for i in range(d):
        if kind == "INTER_AREA":  # that enlarges
            x = math.floor(i * scale)
            f = F((i + 1) - (x + 1) * inv)
            f = F(0) if f <= 0 else F(f - math.floor(f))
        else:
            f = F((i + 0.5) * scale - 0.5)
            x = math.floor(f)
            f = F(f - F(x))
        if not rows and (x < 0 or x >= s - 1):
            x, f = min(max(x, 0), s - 1), F(0)
        at.append([min(max(v, 0), s - 1) for v in (x, x + 1)])
        weights.append([int(np.rint(v * F(2048))) for v in (F(1) - f, f)])
    return at, weights


def _linear_exact(s, d):
    scale, at, weights = 1. / (d / s), [], []
    for i in range(d):
        f = scale * (i + .5) - .5
        x = math.floor(f)
        if x < 0 or s == 1 or x >= s - 1:
            x, w = min(max(x, 0), s - 1), 0
        else:
            w = int(np.rint((f - x) * 256))
        at.append([x, min(x + 1, s - 1)])
        weights.append([256 - w, w])
    return at, weights


def _area(g, v, fy, fx):
    """The mean of fy * fx pixels. It is computed as float(sum) * float(1 / n), and halves go to the even neighbour, but for 2 x 2."""
    n = fy * fx
    if n > 1 << 14:
        raise ValueError(f"resize: INTER_AREA of {fy} x {fx} pixels")
    for axis, f in ((2, fy), (3, fx)):
        if f > 1:
            parts = [g.pick(v, axis, range(j, v.size[axis - 2], f)) for j in range(f)]
            v = g.sum([(p, 1) for p in parts])
    s = np.arange(255 * n + 1)
    want = np.rint(s.astype(F) * (F(1) / F(n))).astype(np.int64)
    if (fy, fx) == (2, 2) or n % 2:
        out, got = g.div(g.add(v, n // 2), n), (s + n // 2) // n
    else:
        quotient = g.div(v, n)
        odd = g.sub(quotient, g.mul(g.div(quotient, 2), 2))
        odd.lo, odd.hi = 0, 1
        out, got = g.div(g.add(g.add(v, n // 2 - 1), odd), n), (s + n // 2 - 1 + s // n % 2) // n
    if (fy, fx) != (2, 2) and not np.array_equal(got, want):
        raise ValueError(f"resize: INTER_AREA of {fy} x {fx} pixels is not exact")
    return g.clamp(out)


INTERPOLATIONS = ("INTER_NEAREST", "INTER_LINEAR", "INTER_AREA", "INTER_LINEAR_EXACT", "INTER_NEAREST_EXACT")


def resize(g, planes, a):
    h, w, kind = a["height"], a["width"], a["interpolation"]
    if h < 1 or w < 1:
        raise ValueError(f"resize to {w}x{h}")
    if kind not in INTERPOLATIONS:
        raise ValueError(f"resize: {kind} is not supported: OpenCV computes it in floating point, and not alike on every machine")
    (v,) = planes
    if v.size == [h, w]:
        return [v]
    if kind.startswith("INTER_NEAREST"):
        at = _nearest if kind == "INTER_NEAREST" else _nearest_exact
        return [g.pick(g.pick(v, 2, at(v.h, h)), 3, at(v.w, w))]
    whole = v.h % h == 0 and v.w % w == 0
    if (v.h, v.w) == (2 * h, 2 * w):  # all of them are the mean of 2 x 2 pixels then
        return [_area(g, v, 2, 2)]
    if kind == "INTER_AREA" and v.h >= h and v.w >= w:
        if not whole:
            raise ValueError(f"resize: INTER_AREA from {v.w}x{v.h} to {w}x{h}, which are no whole factors")
        return [_area(g, v, v.h // h, v.w // w)]
    if kind == "INTER_LINEAR_EXACT":
        x = g.fir(v, 3, *_linear_exact(v.w, w))
        return [g.shr(g.fir(x, 2, *_linear_exact(v.h, h), 1 << 15), 16)]
    x = g.shr(g.fir(v, 3, *_linear(v.w, w, kind, False)), 4)
    return [g.shr(g.fir(x, 2, *_linear(v.h, h, kind, True), 2, each=16), 2)]


WRITTEN = {"CvtColor": (("code",), cvt_color), "InRange": (("lowerb", "upperb"), in_range),
           "Resize": (("width", "height", "interpolation"), resize)}
