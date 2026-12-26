"""ffmpeg filters as exact arithmetic on planes (scripts/vision_ints.py): operators of the domain nfcxx.ffmpeg.

Each is what libavfilter 6.1.1 computes for 8 bits, including its rounding and what it does at the edges, with the numbers that
do not depend on the pixels already worked out by scripts/vision_ffmpeg_filters.py. Nothing here is proved, unlike lean/Vision:
tests/lean-pathb/vision/front.py compares it with ffmpeg.
"""
import math

import numpy as np


def _clip(at, n):
    return np.clip(np.asarray(at), 0, n - 1)


def _around(g, v, border):
    """The 3 x 3 pixels around each: border is that of `convolution`, or `neighbor`, that of erosion."""
    def index(n, far, near=None):
        return [_clip([abs(i + d) if i + d < n else far(i + d) for i in range(n)], n) for d in (-1, 0, 1)]
    mirrored = {"ffmpeg": lambda n: lambda i: 2 * n - 1 - i, "reflect101": lambda n: lambda i: 2 * n - 2 - i}
    if border == "neighbor":  # rows are repeated, columns mirrored
        rows = [_clip(np.arange(v.h) + d, v.h) for d in (-1, 0, 1)]
        cols = index(v.w, mirrored["reflect101"](v.w))
    elif border in mirrored:
        rows, cols = (index(n, mirrored[border](n)) for n in (v.h, v.w))
    else:
        raise ValueError(f"the border {border}")
    return [g.pick(g.pick(v, 2, r), 3, c) for r in rows for c in cols]


# --- windows

def _window(g, v, axis, radius, weights, reflect=False):
    n = v.size[axis - 2]
    at = np.arange(n)[:, None] + np.arange(-radius, radius + 1)
    if reflect:
        at = np.where(at < 0, -1 - at, np.where(at >= n, 2 * n - 1 - at, at))
    return g.fir(v, axis, at, np.tile(weights, (n, 1)))


def _boxblur(g, planes, a):
    v, r = planes[0], a["radius"]
    n = 2 * r + 1
    if r < 0 or 2 * r > min(v.size):
        raise ValueError(f"boxblur: the radius {r} for {v.w}x{v.h}")
    inv = ((1 << 16) + n // 2) // n
    for axis in (3, 2):
        for _ in range(a["power"]):
            v = g.shr(g.add(g.mul(_window(g, v, axis, r, [1] * n, True), inv), 1 << 15), 16)
            v = g.clamp(v)
    return [v]


def _avgblur(g, planes, a):
    v, x, y = planes[0], a["radius_x"], a["radius_y"]
    v = _window(g, _window(g, v, 2, y, [1] * (2 * y + 1)), 3, x, [1] * (2 * x + 1))
    return [g.div(v, (2 * x + 1) * (2 * y + 1))]


def _unsharp(g, planes, a):
    v, bits = planes[0], 0
    soft = v
    for axis, n in ((2, a["size_y"]), (3, a["size_x"])):
        soft = _window(g, soft, axis, n // 2, [math.comb(n - 1, i) for i in range(n)])
        bits += n - 1
    soft = g.shr(g.add(soft, 1 << (bits - 1)), bits)
    return [g.clamp(g.add(v, g.shr(g.mul(g.sub(v, soft), a["amount"]), 16)))]


def _median(g, planes, a):
    """Of 3 x 3."""
    v = planes[0]
    rows, cols = ([_clip(np.arange(n) + d, n) for d in (-1, 0, 1)] for n in v.size)
    p = [g.pick(g.pick(v, 2, r), 3, c) for r in rows for c in cols]
    for i, j in ((1, 2), (4, 5), (7, 8), (0, 1), (3, 4), (6, 7), (1, 2), (4, 5), (7, 8), (0, 3), (5, 8), (4, 7), (3, 6), (1, 4), (2, 5),
                 (4, 7), (4, 2), (6, 4), (4, 2)):
        p[i], p[j] = g.min(p[i], p[j]), g.max(p[i], p[j])
    return [p[4]]


def _limited(kind):
    def f(g, planes, a):
        v, t = planes[0], min(a["threshold"], 255)
        p = _around(g, v, "neighbor")
        p = p[:4] + p[5:]
        if kind in ("erosion", "dilation"):
            m = v
            for i, q in enumerate(p):
                if a["coordinates"] >> i & 1:
                    m = (g.min if kind == "erosion" else g.max)(m, q)
        else:
            m = p[0]
            for q in p[1:]:
                m = g.add(m, q)
            m = g.shr(m, 3)
            m = (g.max if kind == "inflate" else g.min)(m, v)
        if t < 255:
            m = g.max(m, g.add(v, -t)) if kind in ("erosion", "deflate") else g.min(m, g.add(v, t))
        return [m]
    return f


def _edges(suma, sumb, unit=1):
    """The length of two differences, in float32."""
    def f(g, planes, a):
        p = _around(g, planes[0], a["border"])
        x, y = (g.real(g.sum([(p[i], k) for i, k in enumerate(w)])) for w in (suma, sumb))
        if unit != 1:
            x, y = x / unit, y / unit
        return [((x.square() + y.square()).sqrt() * a["scale"] + a["delta"]).byte()]
    return f


def _kirsch(g, planes, a):
    p = _around(g, planes[0], a["border"])
    ring = p[:4] + p[5:]  # ffmpeg's order, which is not the way around the pixel
    all_ = g.sum([(q, -3) for q in ring])
    best = None
    for i in range(8):  # 5 for three in a row, -3 for the others
        s = g.add(all_, g.mul(g.sum([(ring[(i + j) % 8], 1) for j in range(3)]), 8))
        best = s if best is None else g.max(best, s)
    return [(g.real(best) * a["scale"] + a["delta"]).byte()]


def _pixelize(g, planes, a):
    v, sizes, mode = planes[0], (a["height"], a["width"]), a["mode"]
    whole = []
    for axis, size in zip((2, 3), sizes):
        n = v.size[axis - 2]
        size = min(size, n)
        at = np.arange(0, n, size)[:, None] + np.arange(size)
        whole.append((n // size, n % size, size))
        if mode == "avg":
            v = g.fir(v, axis, at, (at < n).astype(int))
        else:
            parts = [g.pick(v, axis, np.minimum(at[:, j], n - 1)) for j in range(size)]
            v = parts[0]
            for q in parts[1:]:
                v = (g.min if mode == "min" else g.max)(v, q)
    if mode == "avg":  # the blocks at the right and the lower edge are smaller
        tiles = []
        for ys, h in ((range(whole[0][0]), whole[0][2]), ([whole[0][0]], whole[0][1])):
            if h:
                row = [g.div(g.pick(g.pick(v, 2, ys), 3, xs), h * w)
                       for xs, w in ((range(whole[1][0]), whole[1][2]), ([whole[1][0]], whole[1][1])) if w]
                tiles.append(g.beside(*map(g.clamp, row)))
        v = tiles[0] if len(tiles) == 1 else g.stack(*tiles)
    for axis, n, (_, _, size) in zip((2, 3), planes[0].size, whole):
        v = g.pick(v, axis, np.arange(n) // size)
    return [v]


# --- pixels that move

def _fill(g, h, w, value):
    return [g.flat(h, w, value)] if h > 0 and w > 0 else []


def _join(g, axis, parts):
    if axis == 3:
        return g.beside(*parts)
    v = parts[0]
    for p in parts[1:]:
        v = g.stack(v, p)
    return v


def _pad(g, planes, a):
    v, x, y, w, h, c = planes[0], *(a[k] for k in ("x", "y", "width", "height", "value"))
    if min(x, y) < 0 or x + v.w > w or y + v.h > h:
        raise ValueError(f"pad: {v.w}x{v.h} at {x},{y} in {w}x{h}")
    v = _join(g, 3, _fill(g, v.h, x, c) + [v] + _fill(g, v.h, w - x - v.w, c))
    return [_join(g, 2, _fill(g, y, w, c) + [v] + _fill(g, h - y - v.h, w, c))]


def _stack(axis):
    return lambda g, planes, a: [_join(g, axis, planes)]


def _overlay(g, planes, a):
    """The second image over the first, whose pixels it replaces."""
    v, o = planes
    x, y = a["x"], a["y"]
    left, top, right, bottom = max(x, 0), max(y, 0), min(x + o.w, v.w), min(y + o.h, v.h)
    if left >= right or top >= bottom:
        return [v]
    mid = [g.pick(g.pick(o, 2, range(top - y, bottom - y)), 3, range(left - x, right - x))]
    band = g.pick(v, 2, range(top, bottom))
    row = ([g.pick(band, 3, range(left))] if left else []) + mid + ([g.pick(band, 3, range(right, v.w))] if right < v.w else [])
    rows = ([g.pick(v, 2, range(top))] if top else []) + [_join(g, 3, row)] + ([g.pick(v, 2, range(bottom, v.h))] if bottom < v.h else [])
    return [_join(g, 2, rows)]


def _shift(g, planes, a):
    v = planes[0]
    for axis, d in ((2, a["y"]), (3, a["x"])):
        n = v.size[axis - 2]
        at = np.arange(n) - d
        v = g.pick(v, axis, at % n if a["edge"] == "wrap" else _clip(at, n))
    return [v]


def _fillborders(g, planes, a):
    v, mode, c = planes[0], a["mode"], a["value"]
    if mode == "fixed":
        v = g.pick(g.pick(v, 2, range(a["top"], v.h - a["bottom"])), 3, range(a["left"], v.w - a["right"]))
        return _pad(g, [v], {"x": a["left"], "y": a["top"], "width": planes[0].w, "height": planes[0].h, "value": c})
    if mode == "fade":
        for axis, lo, hi in ((2, a["top"], a["bottom"]), (3, a["left"], a["right"])):
            n, parts = v.size[axis - 2], []
            for i, j, size, pos in ((0, lo, lo, lambda i: lo - i), (lo, n - hi, 0, None), (n - hi, n, hi, lambda i: i - (n - hi))):
                if i < j:
                    p = g.pick(v, axis, range(i, j))
                    parts.append(_faded(g, p, axis, c, [pos(k) for k in range(i, j)], size) if size else p)
            v = _join(g, axis, parts)
        return [v]
    for axis, lo, hi in ((3, a["left"], a["right"]), (2, a["top"], a["bottom"])):
        n = v.size[axis - 2]
        at = np.arange(n)
        first, last = at < lo, at >= n - hi
        near, far = {"smear": (lambda i: lo, lambda i: n - hi - 1), "mirror": (lambda i: 2 * lo - 1 - i, lambda i: 2 * (n - hi) - 1 - i),
                     "reflect": (lambda i: 2 * lo - i, lambda i: 2 * (n - hi) - 2 - i),
                     "wrap": (lambda i: n - hi - lo + i, lambda i: lo + i - (n - hi))}[mode]
        v = g.pick(v, axis, np.where(first, near(at), np.where(last, far(at), at)))
    return [v]


def _faded(g, v, axis, fill, pos, size):
    """Between the pixels (0) and fill (size)."""
    shape, pos = (1, 1, -1, 1) if axis == 2 else (1, 1, 1, -1), np.array(pos)
    t = g._new(v, 0, 255 * 256 * size, "Mul", g.int(v), g.const((256 * (size - pos)).reshape(shape)))
    t = g.div(t, size)
    return g.clamp(g.shr(g._new(t, 0, t.hi + 255 * 256, "Add", g.int(t), g.const((fill * 256 * pos // size).reshape(shape))), 8))


def _field(g, planes, a):
    v = planes[0]
    return [g.pick(v, 2, range(int(a["type"] == "bottom"), v.h, 2))]


def _il(g, planes, a):
    v = planes[0]
    if v.h % 2:
        raise ValueError("il: a plane with an odd number of rows")
    half, y, s = v.h // 2, np.arange(v.h), a["swap"]
    at = {"none": y ^ s, "deinterleave": np.where(y < half, 2 * y + s, 2 * (y - half) + (1 - s)),
          "interleave": np.where(y % 2 == s, y // 2, y // 2 + half)}[a["mode"]]
    return [g.pick(v, 2, at)]


def _draw(g, planes, a):
    """A box or a grid: pixels in it are (1 - alpha) * v + alpha * value, once for each pixel of the luma that a pixel stands for.
    table: that function of v, or its inverse. rows, cols, rows_out, cols_out: rows * cols - rows_out * cols_out times."""
    v = planes[0]
    one = g.flat(v.h, v.w, 1)

    def times(r, c):
        r, c = np.reshape(r, (1, 1, -1, 1)), np.reshape(c, (1, 1, 1, -1))
        t = g._new(v, int(r.min()), int(r.max()), "Mul", g.int(one), g.const(r))
        return g._new(v, int(r.min() * c.min()), int(r.max() * c.max()), "Mul", g.int(t), g.const(c))
    n = g.sub(times(a["rows"], a["cols"]), times(a["rows_out"], a["cols_out"]))
    n.lo = 0
    now = v
    for i in range(min(n.hi, 4)):
        if (list(a["table"]) == [a["table"][0]] * 256) and i:
            break
        now = g.table(a["table"], now)
        v = g.where("Greater", n, i, now, v)
    return [v]


# --- several planes

def _hue(g, planes, a):
    (u, v), s, c = [g.add(p, -128) for p in planes], a["sin"], a["cos"]
    half = (1 << 15) + (128 << 16)
    return [g.clamp(g.shr(g.sum(t, half), 16)) for t in ([(u, c), (v, -s)], [(u, s), (v, c)])]


def _colormatrix(g, planes, a):
    y, u, v = planes
    c, du, dv = a["coefficients"], g.add(u, -128), g.add(v, -128)
    small = g.sum([(du, c[0]), (dv, c[1])], 1081344)
    if small.size != y.size:
        for axis in (2, 3):
            n = y.size[axis - 2]
            small = g.pick(small, axis, np.arange(n) >> (small.size[axis - 2] != n))
    return [g.clamp(g.shr(g.add(small, g.mul(g.add(y, -16), 65536)), 16)),
            *(g.clamp(g.shr(g.sum([(du, c[i]), (dv, c[i + 1])], 8421376), 16)) for i in (2, 4))]


def _colorchannelmixer(g, planes, a):
    t = np.reshape(a["tables"], (3, 3, 256))
    return [g.clamp(g.add(g.add(g.table(t[i][0], planes[0]), g.table(t[i][1], planes[1])), g.table(t[i][2], planes[2]))) for i in range(3)]


def _spread(p):
    return p[0].max(p[1]).max(p[2]), p[0].min(p[1]).min(p[2])


def _colorbalance(g, planes, a):
    p = [g.real(v) / 255 for v in planes]
    hi, lo = _spread(p)
    li = hi + lo
    b, scale = np.float32(0.333), np.float32(0.7)
    dark = ((b - li) * 4 + 0.5).clip(0, 1) * scale
    mid = ((li - b) * 4 + 0.5).clip(0, 1) * ((1.0 - li - b) * 4 + 0.5).clip(0, 1) * scale
    light = ((li + b - 1) * 4 + 0.5).clip(0, 1) * scale
    out = []
    for v, s, m, h in zip(p, a["shadows"], a["midtones"], a["highlights"]):
        out.append(((v + dark * s + mid * m + light * h).clip(0, 1) * 255).nearest())
    return out


def _vibrance(g, planes, a):
    """The planes and the numbers are G B R."""
    one = np.float32(1) / np.float32(255)
    p = [g.real(v) * one for v in planes]
    hi, lo = _spread(p)
    spread, k = hi - lo, a["luma"]
    luma = p[0] * k[0] + p[2] * k[2] + p[1] * k[1]
    out = []
    for v, x in zip(p, a["balance"]):
        x = np.float32(a["intensity"]) * np.float32(x)
        sign = np.float32((1 if a["alternate"] else -1) * (1 if x > 0 else -1))
        c = (1 - spread * sign) * x + 1
        out.append(((luma + (v - luma) * c) * 255).byte())
    return out


def _colorcontrast(g, planes, a):
    """G B R."""
    G, B, R = (g.real(v) for v in planes)
    (rc, gm, by), (rcw, gmw, byw) = ([np.float32(v) for v in a[k]] for k in ("contrast", "weights"))
    rc, gm, by = (v * np.float32(0.5) for v in (rc, gm, by))
    scale = np.float32(1) / (gmw + byw + rcw)
    gd, bd, rd = G - (B + R) * 0.5, B - (R + G) * 0.5, R - (G + B) * 0.5
    x, y, z = gd * gm, bd * by, rd * rc
    n = [((a0 * gmw + a1 * byw + a2 * rcw) * scale).clip(0, 255)
         for a0, a1, a2 in ((G + x, G - y, G - z), (B - x, B + y, B - z), (R - x, R - y, R + z))]
    hi, lo = _spread([R, G, B])
    top, low = _spread([n[2], n[0], n[1]])
    lf = (hi + lo) / (top + low + np.finfo(np.float32).eps)
    return [(v + (v * lf - v) * a["preserve"]).byte() for v in n]


def _colorcorrect(g, planes, a):
    y, u, v = planes
    one = np.float32(1) / np.float32(255)
    for axis in (2, 3):
        n = u.size[axis - 2]
        y = g.pick(y, axis, np.arange(n) << (n != y.size[axis - 2]))
    y, out = g.real(y) * one, []
    for p, lo, hi in zip((u, v), a["low"], a["high"]):
        lo, hi = np.float32(lo), np.float32(hi)
        out.append((((g.real(p) * one - 0.5 + y * (hi - lo) + lo) * a["saturation"] + 0.5) * 255).byte())
    return out


# --- several images

def _lut2(g, planes, a):
    return [g.table(a["table"], g.add(g.mul(planes[1], 256), planes[0]))]


def _blend(g, planes, a):
    """top and bottom. opacity is of the modes that have no table."""
    t, b = planes
    if a["mode"] == "normal":
        k = np.float32(a["opacity"])
        return [(g.real(t) * k + g.real(b) * (np.float32(1) - k)).byte()]
    both = {"addition": lambda: g.clamp(g.add(t, b)), "subtract": lambda: g.clamp(g.sub(t, b)), "average": lambda: g.shr(g.add(t, b), 1),
            "darken": lambda: g.min(t, b), "lighten": lambda: g.max(t, b), "difference": lambda: _distance(g, t, b),
            "multiply": lambda: g.div(g.mul(t, b), 255), "screen": lambda: _negative(g, g.div(g.mul(_negative(g, t), _negative(g, b)), 255))}
    if a["mode"] not in both:
        raise ValueError(f"blend: no formula for {a['mode']} (its table is lut2)")
    return [both[a["mode"]]()]


BLEND = ("normal", "addition", "subtract", "average", "darken", "lighten", "difference", "multiply", "screen")


def _negative(g, v):
    return g.add(g.mul(v, -1), 255)


def _distance(g, a, b):
    d = g.sub(g.max(a, b), g.min(a, b))
    d.lo, d.hi = max(d.lo, 0), min(d.hi, 255)
    return d


def _masked(kind):
    def f(g, planes, a):
        v, x, y = planes
        dx, dy = _distance(g, v, x), _distance(g, v, y)
        return [g.where("Greater", dx, dy, y, x) if kind == "min" else g.where("Greater", dy, dx, y, x)]
    return f


def _maskedthreshold(g, planes, a):
    v, ref = planes
    if a["mode"] == "abs":
        return [g.where("Greater", _distance(g, v, ref), a["threshold"], ref, v)]
    return [g.where("Greater", g.sub(ref, v), a["threshold"], v, g.clamp(g.add(ref, -a["threshold"])))]


def _maskedmerge(g, planes, a):
    b, o, m = planes
    s = g.add(g.add(g.mul(b, _negative(g, m)), g.mul(o, m)), 127)
    return [g.clamp(g.div(s, 255))]


def _threshold(g, planes, a):
    v, t, lo, hi = planes
    return [g.where("Greater", v, t, hi, lo)]


_EDGE = ("scale", "delta", "border")
PREWITT = (-1, -1, -1, 0, 0, 0, 1, 1, 1), (-1, 0, 1, -1, 0, 1, -1, 0, 1)
SOBEL = (-1, -2, -1, 0, 0, 0, 1, 2, 1), (-1, 0, 1, -2, 0, 2, -1, 0, 1)
SCHARR = (-47, -162, -47, 0, 0, 0, 47, 162, 47), (-47, 0, 47, -162, 0, 162, -47, 0, 47)
ROBERTS = (1, -1, 0, 0, 0, 0, 0, 0, 0), (0, 0, 0, -1, 1, 0, 0, 0, 0)

WRITTEN = {
    "boxblur": (("radius", "power"), _boxblur),
    "avgblur": (("radius_x", "radius_y"), _avgblur),
    "unsharp": (("size_x", "size_y", "amount"), _unsharp),
    "median": ((), _median),
    "erosion_limited": (("coordinates", "threshold"), _limited("erosion")),
    "dilation_limited": (("coordinates", "threshold"), _limited("dilation")),
    "inflate": (("threshold",), _limited("inflate")),
    "deflate": (("threshold",), _limited("deflate")),
    "prewitt": (_EDGE, _edges(*PREWITT)), "sobel": (_EDGE, _edges(*SOBEL)), "roberts": (_EDGE, _edges(*ROBERTS)),
    "scharr": (_EDGE, _edges(*SCHARR, 256)), "kirsch": (_EDGE, _kirsch),
    "pixelize": (("width", "height", "mode"), _pixelize),
    "pad": (("x", "y", "width", "height", "value"), _pad),
    "hstack": ((), _stack(3)), "vstack": ((), _stack(2)),
    "overlay": (("x", "y"), _overlay),
    "chromashift": (("x", "y", "edge"), _shift),
    "fillborders": (("left", "right", "top", "bottom", "mode", "value"), _fillborders),
    "field": (("type",), _field),
    "il": (("mode", "swap"), _il),
    "draw": (("table", "rows", "cols", "rows_out", "cols_out"), _draw),
    "hue": (("sin", "cos"), _hue),
    "colormatrix": (("coefficients",), _colormatrix),
    "colorchannelmixer": (("tables",), _colorchannelmixer),
    "colorbalance": (("shadows", "midtones", "highlights"), _colorbalance),
    "vibrance": (("intensity", "balance", "luma", "alternate"), _vibrance),
    "colorcontrast": (("contrast", "weights", "preserve"), _colorcontrast),
    "colorcorrect": (("low", "high", "saturation"), _colorcorrect),
    "lut2": (("table",), _lut2),
    "blend": (("mode", "opacity"), _blend),
    "maskedmin": ((), _masked("min")), "maskedmax": ((), _masked("max")),
    "maskedthreshold": (("threshold", "mode"), _maskedthreshold),
    "maskedmerge": ((), _maskedmerge),
    "threshold": ((), _threshold),
}
