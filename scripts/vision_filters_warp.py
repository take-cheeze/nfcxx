"""ffmpeg filters that read a pixel at a place they compute (rotate, perspective, ...), and others that work with more than 32 bits,
as exact arithmetic (scripts/vision_ints.py).

Operators of the domain nfcxx.ffmpeg like those of scripts/vision_filters.py. The numbers that do not depend on the size of a
plane are worked out by scripts/vision_ffmpeg_warp.py; those that are doubles come as text, for ONNX has no attributes of that
type. All from the source of libavfilter 6.1.1; nothing here is proved: tests/lean-pathb/vision/front.py compares it with ffmpeg.
"""
import functools
import math

import numpy as np

from vision_filters_key import _all, _bit, _lut3d, libm
from vision_filters import _distance

f64 = np.float64


def _low(g, v, bits):
    """The lower bits of a number, of a negative one as in C."""
    return g.clamp(g.sub(v, g.mul(g.shr(v, bits), 1 << bits)), 0, (1 << bits) - 1)


def _within(g, y, x, h, w):
    """1 where y is a row and x a column of h x w, else 0."""
    return _all(g, *(_bit(g, "Greater", v, -1) for v in (y, x)), *(g.where("Greater", v, n - 1, 0, 1) for v, n in ((y, h), (x, w))))


def _or_fill(g, inside, v, fill):
    return g.clamp(g.where("Equal", inside, 1, v, fill))


def _corners(g, v, y, x):
    """The pixels at (y, x), one to the right, one below, and both, in the plane."""
    y0, y1, x0, x1 = (g.clamp(g.add(p, d), 0, n - 1) for p, n in ((y, v.h), (x, v.w)) for d in (0, 1))
    return g.at(v, y0, x0), g.at(v, y0, x1), g.at(v, y1, x0), g.at(v, y1, x1)


def _rotate(g, planes, a):
    """turn: [cosine, sine] * 2^16."""
    (c, s), h, w = a["turn"], a["height"], a["width"]
    ih, iw = planes[0].size

    def half(v):
        return v // 2 if v >= 0 else -(-v // 2)
    x0, y0 = half(-(w - 1) * c) + half(-(h - 1) * s) + half(65536 * (iw - 1)), half((w - 1) * s) + half(-(h - 1) * c) + half(65536 * (ih - 1))
    x = g.add(g.rows([x0 + j * s for j in range(h)], w), g.cols([i * c for i in range(w)], h))
    y = g.add(g.rows([y0 + j * c for j in range(h)], w), g.cols([-i * s for i in range(w)], h))
    row, col = g.shr(y, 16), g.shr(x, 16)
    inside = _within(g, g.add(row, 1), g.add(col, 1), ih + 2, iw + 2)
    out = []
    for v, fill in zip(planes, a["fill"]):
        if a["bilinear"]:
            # the first pixel is cut to the plane and then the next one is taken, unlike _corners
            y0, x0 = g.clamp(row, 0, ih - 1), g.clamp(col, 0, iw - 1)
            y1, x1 = g.clamp(g.add(y0, 1), 0, ih - 1), g.clamp(g.add(x0, 1), 0, iw - 1)
            fx, fy = _low(g, x, 16), g.long(_low(g, y, 16))
            top, low = (g.add(g.mul(g.at(v, r, x0), 65536), g.mul(g.sub(g.at(v, r, x1), g.at(v, r, x0)), fx)) for r in (y0, y1))
            t = g.shr(g.add(g.mul(g.long(top), 65536), g.mul(g.sub(g.long(low), g.long(top)), fy)), 32)
            t = g.short(g.clamp(t))
        else:
            t = g.at(v, g.clamp(row, 0, ih - 1), g.clamp(col, 0, iw - 1))
        out.append(_or_fill(g, inside, t, fill))
    return out


def _shear(g, planes, a):
    """shear: how far a row moves for each row, and a column for each column; step: 1 << the subsampling."""
    f32 = np.float32
    v, (shx, shy), (hsub, vsub) = planes[0], map(f32, a["shear"]), a["step"]
    h, w = v.size
    fill = a["fill"]
    if h < 2 or w < 2:
        return [g.flat(h, w, fill)]
    wx, wy = f32(vsub) * shx * f32(h) * f32(.5) / f32(hsub), f32(hsub) * shy * f32(w) * f32(.5) / f32(vsub)
    if not a["bilinear"]:
        wx, wy = f32(int(wx)), f32(int(wy))
    ys, xs = np.arange(h).astype(f32), np.arange(w).astype(f32)
    x = g.real_cols(xs, h, f32) + g.real_rows(f32(vsub) * shx * ys / f32(hsub), w, f32) - wx
    y = g.real_rows(ys, w, f32) + g.real_cols(f32(hsub) * shy * xs / f32(vsub), h, f32) - wy
    if a["bilinear"]:
        inside = _all(g, *(g.above(np.float32(0), p, 0, 1) for p in (x, y)), *(g.above(np.float32(n - 1), p, 1, 0) for p, n in ((x, w), (y, h))))
        col, row = x.clip(0, w - 1).int(), y.clip(0, h - 1).int()
        du, dv = x - g.real(col), y - g.real(row)
        weights = (1 - du) * (1 - dv), du * (1 - dv), (1 - du) * dv, du * dv
        t = functools.reduce(lambda p, q: p + q, [k * g.real(p) for k, p in zip(weights, _corners(g, v, row, col))]).nearest()
    else:
        col, row = x.int(), y.int()
        inside = _within(g, row, col, h - 1, w - 1)
        t = g.at(v, g.clamp(row, 0, h - 1), g.clamp(col, 0, w - 1))
    return [_or_fill(g, inside, t, fill)]


def _lenscorrection(g, planes, a):
    v = planes[0]
    h, w = v.size
    (cx, cy), (k1, k2) = (float(c) for c in a["center"]), (int(float(k) * (1 << 24)) for k in a["k"])
    cx, cy = int(cx * w), int(cy * h)
    offx, offy = np.arange(w) - cx, np.arange(h) - cy
    r2inv = (4 << 60) // (w * w + h * h)
    d2 = g.long(g.add(g.rows(offy ** 2, w), g.cols(offx ** 2, h)))
    r2 = g.shr(g.add(g.mul(d2, r2inv), 1 << 31), 32)
    r4 = g.shr(g.add(g.mul(r2, r2), 1 << 27), 28)
    factor = g.shr(g.add(g.add(g.mul(r2, k1), g.mul(r4, k2)), (1 << 27) + (1 << 52)), 28)
    x, y = (g.add(g.mul(factor, g.long(p)), 1 << 23) for p in (g.cols(offx, h), g.rows(offy, w)))
    col, row = g.short(g.add(g.shr(x, 24), cx)), g.short(g.add(g.shr(y, 24), cy))
    inside = _within(g, row, col, h, w)
    if a["bilinear"]:
        most = (1 << 24) - 1

        def part(p, off, spread, size):
            """How far behind the pixel, * 2^24. On the left it is counted from the other side."""
            back = _low(g, g.add(g.mul(p, -1), 1 << 24), 24)  # of -factor * offset + 2^23
            return g.where("Greater", spread(off, size), -1, _low(g, p, 24), g.add(g.mul(back, -1), most))
        du, dv = part(x, offx, g.cols, h), part(y, offy, g.rows, w)
        p = [g.long(q) for q in _corners(g, v, row, col)]
        nu, nv = g.add(g.mul(du, -1), most), g.add(g.mul(dv, -1), most)
        top, low = (g.add(g.mul(nu, l), g.mul(du, r)) for l, r in (p[:2], p[2:]))
        t = g.short(g.clamp(g.shr(g.add(g.add(g.mul(nv, top), g.mul(dv, low)), 1 << 47), 48)))
    else:
        t = g.at(v, g.clamp(row, 0, h - 1), g.clamp(col, 0, w - 1))
    return [_or_fill(g, inside, t, a["fill"])]


def _perspective(g, planes, a):
    """Where a pixel comes from: (m0 x + m1 y + m2) / (m6 x + m7 y + m8) and (m3 x + m4 y + m5) / the same. sub: that of the planes."""
    m, (sw, sh) = [float(k) for k in a["matrix"]], a["sub"]
    h, w = planes[0].size
    xs, ys = (np.arange(w) << sw).astype(f64), (np.arange(h) << sh).astype(f64)

    def line(k):
        with np.errstate(over="ignore", invalid="ignore"):
            here = (m[k] * xs)[None] + (m[k + 1] * ys)[:, None] + m[k + 2]
            return g.real_cols(m[k] * xs, h) + g.real_rows(m[k + 1] * ys, w) + m[k + 2], here
    under, n = line(6)
    if under.lo <= 0 <= under.hi:
        raise ValueError("perspective: the horizon is in the frame")

    def place(k, sub):
        over, z = line(k)
        z = np.rint(256 * z / n)
        lo, hi = z.min(), z.max()
        if not -2 ** 31 <= lo <= hi < 2 ** 31:
            raise ValueError("perspective: a place too far away")
        p = over * 256 / under
        p = g.shr(g.short((p if max(-p.lo, p.hi) < 2 ** 31 else p.clip(lo, hi)).lrint()), sub)
        return g.shr(p, 8), _low(g, p, 8)
    (col, du), (row, dv) = place(0, sw), place(3, sh)
    out = []
    for v in planes:
        if a["cubic"]:
            table = np.reshape(a["cubic"], (256, 4))
            kx, ky = ([g.table(table[:, i].tolist(), d) for i in range(4)] for d in (du, dv))
            cols, rows = ([g.clamp(g.add(p, i - 1), 0, size - 1) for i in range(4)] for p, size in ((col, w), (row, h)))
            lines = [g.mul(functools.reduce(g.add, [g.mul(g.at(v, r, c), k) for c, k in zip(cols, kx)]), k) for r, k in zip(rows, ky)]
            t = functools.reduce(g.add, map(g.long, lines))  # 32 bits are enough, but the ranges do not tell
            out.append(g.short(g.clamp(g.shr(g.add(t, 1 << 21), 22))))
        else:
            p = _corners(g, v, row, col)
            top, low = (g.add(g.mul(l, 256), g.mul(g.sub(r, l), du)) for l, r in (p[:2], p[2:]))
            t = g.add(g.mul(top, 256), g.mul(g.sub(low, top), dv))
            out.append(g.clamp(g.shr(g.add(t, 1 << 15), 16)))
    return out


def _displace(g, planes, a):
    """Of each plane: the pixels, how far to the right each comes from, and how far down, + 128."""
    out = []
    for i, fill in enumerate(a["fill"]):
        v, dx, dy = planes[3 * i:3 * i + 3]
        h, w = v.size
        x, y = g.add(dx, g.cols(np.arange(w), h)), g.add(dy, g.rows(np.arange(h), w))  # + 128
        if a["edge"] in ("wrap", "mirror"):
            def index(p, n):
                at = np.arange(n + 255) - 128
                if a["edge"] == "wrap":
                    at %= n
                else:
                    at = np.where(at < 0, -at % n, at)
                    at = np.where(at >= n, n - at % n - 1, at)
                return g.table(at.tolist(), p)
            out.append(g.at(v, index(y, h), index(x, w)))
            continue
        x, y = g.add(x, -128), g.add(y, -128)
        t = g.at(v, g.clamp(y, 0, h - 1), g.clamp(x, 0, w - 1))
        out.append(t if a["edge"] == "smear" else _or_fill(g, _within(g, y, x, h, w), t, fill))
    return out


def _vignette(g, planes, a):
    """place: the angle, the centre, the scales of both axes and the frame's size; step: that of the plane."""
    v = planes[0]
    angle, x0, y0, sx, sy, fw, fh = (float(k) for k in a["place"])
    hypot, cos = libm("hypot", 2), libm("cos")
    far = hypot(fw / 2, fh / 2)
    xs, ys = (np.trunc((np.arange(n) * k - c) * s) for n, k, c, s in ((v.w, a["step"][0], x0, sx), (v.h, a["step"][1], y0, sy)))

    @functools.cache
    def factor(x, y):
        d = hypot(x, y) / far
        c = cos(angle * d)
        k = 0.0 if d > 1 else (c * c) * (c * c)
        return np.float32((1 / k if k else math.inf) if a["backward"] else k)
    rows, r = np.unique(abs(ys), return_inverse=True)
    cols, c = np.unique(abs(xs), return_inverse=True)
    k = np.array([[factor(x, y) for x in cols] for y in rows], dtype=np.float32)
    if not np.isfinite(k).all() or k.max() > 1e30:
        raise ValueError("vignette: a pixel is divided by 0")
    k = g.real_plane(k[r][:, c])
    if a["chroma"]:  # the sum of a float and an int is a float, and that of it and the dither's 0 a double
        return [(k * g.real(g.add(v, -127)) + 127).byte()]
    return [(k * g.real(v)).byte()]


# --- places that depend on the pixel's own

def _deband(g, planes, a):
    """offset: [range, direction]; width: that of the frame."""
    h, w = planes[0].size
    f32, (far, turn) = np.float32, a["offset"]
    turn = f32(turn)
    sinf, cosf = libm("sinf", 1, np.float32), libm("cosf", 1, np.float32)
    ys, xs = np.mgrid[:h, :w].astype(f32)

    def each(f, v):
        flat = v.ravel()
        return np.fromiter(map(f, flat.tolist()), dtype=f32, count=flat.size).reshape(v.shape)
    r = each(sinf, xs * f32(12.9898) + ys * f32(78.233)) * f32(43758.545)
    r = r - np.floor(r)
    way = np.full((h, w), -turn, f32) if turn < 0 else r * turn
    dist = np.full((h, w), -far) if far < 0 else np.trunc(r * f32(far))
    dx, dy = (np.trunc(each(f, way) * dist.astype(f32)).astype(int) for f in (cosf, sinf))
    dx, dy = np.clip(dx, -w, w), np.clip(dy, -h, h)
    dx, dy, x, y = g.plane(dx), g.plane(dy), g.cols(np.arange(w), h), g.rows(np.arange(h), w)
    cols, rows = ([g.clamp(p, 0, n - 1) for p in (g.add(o, d), g.sub(o, d))] for o, d, n in ((x, dx, w), (y, dy, h)))
    new, fits = [], []
    for v, thr in zip(planes, a["threshold"]):
        near = [g.at(v, rows[i], cols[j]) for i, j in ((0, 0), (1, 0), (1, 1), (0, 1))]
        mean = g.shr(functools.reduce(g.add, near), 2)
        new.append(mean)
        fits.append(_all(g, *(g.where("Greater", _distance(g, v, p), thr - 1, 0, 1) for p in ([mean] if a["blur"] else near))))
    if a["coupling"]:
        fits = [_all(g, *fits)] * len(planes)
    return [g.where("Equal", f, 1, n, v) for f, n, v in zip(fits, new, planes)]


def _varblur(g, planes, a):
    """vf_varblur.c: the mean of a square around each pixel, whose radius the second image says, between min and max; of a radius
    between two whole ones, between the means of the two squares, in float. The means are of an integral image, whose sums here
    are made by adding what is 1, 2, 4... places before, along the rows and then down the columns."""
    v, radius = planes
    h, w = v.size
    f32 = np.float32
    small, large = f32(2) * f32(a["least"]) + f32(1), f32(2) * f32(a["most"]) + f32(1)
    scale = (large - small) / f32(255)
    exact = small + np.maximum(f32(0), (2 * np.arange(256) + 1).astype(f32) - small) * scale
    whole = np.floor(exact).astype(int)
    part = exact - whole.astype(f32)

    def before(v, axis, d):  # what is d places before, and nothing before the first
        n = v.size[axis - 2]
        moved = g.pick(v, axis, np.maximum(np.arange(n) - d, 0))
        there = (np.arange(n) >= d).astype(int)
        return g.mul(moved, g.cols(there, v.h) if axis == 3 else g.rows(there, v.w))

    sums = v
    for axis, n in ((3, w), (2, h)):
        sums = before(sums, axis, 1)  # of the pixels before this one, not with it
        d = 1
        while d < n:
            sums = g.add(sums, before(sums, axis, d))
            sums.lo, sums.hi = 0, min(sums.hi, 255 * w * h)
            d *= 2

    x, y = g.cols(np.arange(w), h), g.rows(np.arange(h), w)
    right, under = g.cols(np.arange(w)[::-1], h), g.rows(np.arange(h)[::-1], w)

    def mean(r):
        left, rg, top, bottom = (g.min(r, side) for side in (x, right, y, under))
        x0, x1 = g.clamp(g.sub(x, left), 0, w - 1), g.clamp(g.add(x, rg), 0, w - 1)
        y0, y1 = g.clamp(g.sub(y, top), 0, h - 1), g.clamp(g.add(y, bottom), 0, h - 1)
        tl, tr, bl, br = g.at(sums, y0, x0), g.at(sums, y0, x1), g.at(sums, y1, x0), g.at(sums, y1, x1)
        area = g.mul(g.add(left, rg), g.add(top, bottom))
        area = g.clamp(area, 1, area.hi)
        total = g.clamp(g.sub(g.add(br, tl), g.add(bl, tr)), 0, sums.hi)
        return g.over(total, area, most=255)

    r = g.table([int(i) for i in whole], radius)
    one, two = g.real(mean(r)), g.real(mean(g.add(r, 1)))
    return [(one + (two - one) * g.real_table(part, radius)).nearest()]


def _noise(g, planes, a):
    """noise: what is added, from the row's own place on, and again from there after 4096 pixels."""
    v = planes[0]
    at = g.add(g.rows([a["shift"][y % 4096] for y in range(v.h)], v.w), g.cols(np.arange(v.w) % 4096, v.h))
    return [g.clamp(g.add(v, g.table(a["noise"], at)))]


# --- windows

def _box(g, v, axis, first, n):
    """The sums of n pixels from each of `first` on."""
    size, sums = v.size[axis - 2], {}
    part, k = v, 1
    while k <= n:
        sums[k] = part
        part = g.add(part, g.pick(part, axis, np.minimum(np.arange(size) + k, size - 1)))  # at the end it has too much, which none reads
        k *= 2
    at, total = np.asarray(first), None
    for k in sorted(sums, reverse=True):
        if n & k:
            t = g.pick(sums[k], axis, at)
            total, at = t if total is None else g.add(total, t), np.minimum(at + k, size - 1)
    return total


_DITHER = [[0x00, 0x60, 0x18, 0x78, 0x06, 0x66, 0x1E, 0x7E], [0x40, 0x20, 0x58, 0x38, 0x46, 0x26, 0x5E, 0x3E],
           [0x10, 0x70, 0x08, 0x68, 0x16, 0x76, 0x0E, 0x6E], [0x50, 0x30, 0x48, 0x28, 0x56, 0x36, 0x4E, 0x2E],
           [0x04, 0x64, 0x1C, 0x7C, 0x02, 0x62, 0x1A, 0x7A], [0x44, 0x24, 0x5C, 0x3C, 0x42, 0x22, 0x5A, 0x3A],
           [0x14, 0x74, 0x0C, 0x6C, 0x12, 0x72, 0x0A, 0x6A], [0x54, 0x34, 0x4C, 0x2C, 0x52, 0x32, 0x4A, 0x2A]]


def _gradfun(g, planes, a):
    """The mean of 2r x 2r pixels takes the place of a pixel that is near to it."""
    v, r, thresh = planes[0], a["radius"], a["threshold"]
    h, w = v.size
    if min(h, w) <= 2 * r:
        return [v]
    if h == 2 * r + 1:
        raise ValueError(f"gradfun: {h} rows for the radius {r}")
    half = w // 2
    y = np.arange(h)
    y = np.where(y < r, r, y // 2 * 2)
    y = np.minimum(y, (h - r - 2) // 2 * 2)  # the last row for which there is a new mean
    x = np.maximum(np.arange(w) // 2 - r // 2, 0)
    x = np.minimum(x + 1, half - r)
    rows = _box(g, v, 2, y - r + 2, 2 * r)
    pairs = g.add(g.pick(rows, 3, np.arange(half) * 2), g.pick(rows, 3, np.arange(half) * 2 + 1))
    mean = _box(g, pairs, 3, x, r)
    mean = g.shr(g.mul(mean, (1 << 21) // (r * r)), 16)
    pix = g.mul(v, 128)
    delta = g.sub(mean, pix)
    m = g.shr(g.mul(g.max(delta, g.mul(delta, -1)), thresh), 16)
    m = g.clamp(g.add(g.mul(m, -1), 127), 0, 127)
    # where m is not 0, delta is small enough for a product of 32 bits
    most = 127 * 65536 // thresh + 1
    m = g.shr(g.mul(g.mul(m, m), g.clamp(delta, -most, most)), 14)
    dither = _tiled(g, _DITHER, h, w)
    return [g.clamp(g.shr(g.add(g.add(pix, m), dither), 7))]


def _tiled(g, tile, h, w):
    """An image made of a small one again and again."""
    tile = np.asarray(tile)
    return g.pick(g.plane(tile[:, np.arange(w) % tile.shape[1]]), 2, np.arange(h) % len(tile))


def _guided(g, planes, a):
    """A line for each pixel: the one by which the pixels around it go best to those of the last plane, the mean of all such lines."""
    v, ref = planes[0], planes[-1]
    n, r, eps = a["sub"], a["radius"], np.float32(a["eps"])

    def small(p):
        return g.pick(g.pick(p, 2, np.arange(0, p.h, n)), 3, np.arange(0, p.w, n))

    def mean(p):
        """The sum in the order in which ffmpeg makes it, for the floats are rounded each time."""
        rows, cols = ([np.clip(np.arange(size) + d, 0, size - 1) for d in range(-r, r + 1)] for size in (p.h, p.w))
        total = None
        for i in rows:
            line = g.pick(p, 2, i)
            for j in cols:
                t = g.pick(line, 3, j)
                total = t if total is None else total + t
        return total / np.float32((2 * r + 1) ** 2)
    i = g.real(small(v)) / 255
    p = i if len(planes) == 1 else g.real(small(ref)) / 255
    mi, mii = mean(i), mean(i.square())
    mp, mip = (mi, mii) if len(planes) == 1 else (mean(p), mean(i * p))
    var, cov = mii - mi.square(), mip - mi * mp
    slope = cov / (var + eps).max(eps / 2)  # the maximum changes nothing: the variance is as good as positive
    base = mp - slope * mi
    slope, base = (g.pick(g.pick(mean(q), 2, np.arange(v.h) // n), 3, np.arange(v.w) // n) for q in (slope, base))
    return [_low(g, (slope * g.real(v) + base * 255).int(), 8)]


def _chromakey(g, planes, a):
    """The mean distance of 3 x 3 pixels' colours from the key's. Behind an edge of the frame ffmpeg takes what it has of the pixel
    before, or before the first one of all, the key's colour."""
    u, v = planes[:2]
    (ku, kv), (near, blend), (sw, sh) = a["color"], (float(k) for k in a["key"]), a["sub"]
    h, w = a["size"]
    du, dv = g.add(u, -ku), g.add(v, -kv)

    def square(d):
        return g._new(d, 0, max(d.lo ** 2, d.hi ** 2), "Mul", d, d)
    off = (g.real(g.add(square(du), square(dv)), f64) / (255. * 255. * 2)).sqrt()

    def part(y, x):
        return g.pick(g.pick(off, 2, np.asarray(y) >> sh), 3, np.asarray(x) >> sw)
    ys, xs, total = np.arange(h), np.arange(w), None

    def rows(of, yes, no):
        return g.real_where("Equal", g.rows(of.astype(int), w), 1, yes, no)
    zero = None
    for i in (-1, 0, 1):
        for j in (-1, 0, 1):
            y, x = np.clip(ys + i, 0, h - 1), np.clip(xs + j, 0, w - 1)
            t = part(y, x)
            if i == 1:  # below the last row
                t = rows(ys == h - 1, part(y, np.full(w, w - 2 if j < 0 else w - 1)), t)
            if j < 0:  # left of the first column: what the last pixel of the row before had
                before = part(np.clip(ys + i - 1, 0, h - 1), np.full(w, w - 2))
                if i == 1:
                    before = rows(ys == h - 1, part(np.full(h, h - 1), np.full(w, w - 2)), before)
                none = (ys == 0) | (ys + i - 1 < 0)
                zero = before * 0.0 if zero is None else zero
                before = rows(none, zero, before)
                t = g.real_where("Equal", g.cols((xs == 0).astype(int), h), 1, before, t)
            if i < 0:  # above the first row nothing was ever read
                zero = t * 0.0 if zero is None else zero
                t = rows(ys == 0, zero, t)
            total = t if total is None else total + t
    diff = total / 9.0
    if blend > .0001:
        return [(((diff - near) / blend).clip(0, 1) * 255.0).int()]
    return [g.above(diff, near, 255, 0)]


def _haldclut(g, planes, a):
    """R, G, B, and then the same of the image that is the table; the point (r, g, b) of n for each colour is its pixel r + n g + n^2 b."""
    n, table = a["points"], planes[3:]
    size = n ** 3
    side = round(size ** .5)
    table = [g.pick(g.pick(v, 2, range(side)), 3, range(side)) for v in table]

    def point(i):
        i = g.clamp(i, 0, size - 1)
        return [g.real(g.taken(v, i)) / 255 for v in table]
    return _lut3d(g, planes[:3], a, point)


# --- colorspace

def _to_luma(g, v, like):
    """The chroma for each pixel of the luma."""
    return g.pick(g.pick(v, 2, np.arange(like.h) >> (v.h < like.h)), 3, np.arange(like.w) >> (v.w < like.w))


def _colorspace_yuv(g, planes, a):
    """matrix: for Y, U and V of Y, U, V, * 2^14. zero: the black of both."""
    m, (off, to) = np.reshape(a["matrix"], (3, 3)).tolist(), a["zero"]
    y, u, v = planes[0], *(g.add(p, -128) for p in planes[1:])
    out = []
    for k, luma in zip(m, (True, False, False)):
        s = g.sum([(u, k[1]), (v, k[2])], 1 << 13)
        if luma:
            s = g.add(g.mul(g.add(y, -off), k[0]), _to_luma(g, s, y) if k[1] or k[2] else 1 << 13)
        out.append(g.clamp(g.add(g.shr(s, 14), to if luma else 128)))
    return out


def _colorspace(g, planes, a):
    """to_rgb: R, G and B of Y, U, V, * 2^7; linear, back: tables of 32768 or none, and between them mix of R, G, B, * 2^14;
    to_yuv: of R, G, B, * 2^21. sub: that of the chroma that is made."""
    def times(name, v, shift, lo, hi, plus=0):
        return [g.clamp(g.add(g.shr(g.sum(list(zip(v, k)), 1 << shift - 1), shift), plus), lo, hi) for k in np.reshape(a[name], (3, 3)).tolist()]
    (off, to), (sw, sh) = a["zero"], a["sub"]
    y = g.add(planes[0], -off)
    u, v = (_to_luma(g, g.add(p, -128), y) for p in planes[1:])
    rgb = times("to_rgb", [y, u, v], 7, -32768, 32767)

    def table(name):
        return [g.table(a[name], g.clamp(g.add(c, 2048), 0, 32767)) for c in rgb]
    if a["linear"]:
        rgb = table("linear")
        if a["mix"]:
            rgb = times("mix", rgb, 14, -32768, 32767)
        rgb = table("back")
    luma = times("to_yuv", rgb, 21, 0, 255, to)[0]
    if sw:
        def mean(c):
            four = [g.pick(g.pick(c, 2, range(i, c.h, 1 << sh)), 3, range(j, c.w, 2)) for i in range(1 << sh) for j in (0, 1)]
            return g.shr(g.add(functools.reduce(g.add, four), 1 << sh), 1 + sh)
        rgb = [mean(c) for c in rgb]
    return [luma, *times("to_yuv", rgb, 21, 0, 255, 128)[1:]]


WRITTEN = {
    "colorspace_yuv": (("matrix", "zero"), _colorspace_yuv),
    "colorspace": (("to_rgb", "linear", "mix", "back", "to_yuv", "zero", "sub"), _colorspace),
    "rotate": (("turn", "width", "height", "bilinear", "fill"), _rotate),
    "shear": (("shear", "step", "bilinear", "fill"), _shear),
    "lenscorrection": (("center", "k", "bilinear", "fill"), _lenscorrection),
    "perspective": (("matrix", "sub", "cubic"), _perspective),
    "displace": (("edge", "fill"), _displace),
    "vignette": (("place", "step", "backward", "chroma"), _vignette),
    "deband": (("threshold", "offset", "blur", "coupling"), _deband),
    "varblur": (("least", "most"), _varblur),
    "noise": (("noise", "shift"), _noise),
    "gradfun": (("radius", "threshold"), _gradfun),
    "guided": (("radius", "sub", "eps"), _guided),
    "chromakey": (("color", "key", "sub", "size"), _chromakey),
    "haldclut": (("interp", "at", "part", "step", "points"), _haldclut),
}
