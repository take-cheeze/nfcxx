"""Filters that take noise away, as ONNX operators: what the operators of scripts/vision_filters.py are for the others. Python after
ffmpeg 6.1.1's C, with the same operations in the same order: tested, not proved.

A float is rounded each time that something is added to it, so the order of the terms is ffmpeg's too."""
import math

import numpy as np

from vision_filters_key import libm
from vision_swscale import blurred

f32, f64 = np.float32, np.float64
_BAYER = np.array([[0, 48, 12, 60, 3, 51, 15, 63], [32, 16, 44, 28, 35, 19, 47, 31], [8, 56, 4, 52, 11, 59, 7, 55], [40, 24, 36, 20, 43, 27, 39, 23],
                   [2, 50, 14, 62, 1, 49, 13, 61], [34, 18, 46, 30, 33, 17, 45, 29], [10, 58, 6, 54, 9, 57, 5, 53], [42, 26, 38, 22, 41, 25, 37, 21]])


def _pick2(g, v, rows, cols):
    return g.pick(g.pick(v, 2, rows), 3, cols)


def _bitplanenoise(g, planes, a):
    """White where two of three neighbours have the same bit: the pixels left, right and below; in the first and the last column
    one is below the other one's place, and the last row takes the one above."""
    v, bit = planes[0], a["bit"]
    h, w = v.size
    b = g.table([i >> bit & 1 for i in range(256)], v)
    y, x = np.arange(h), np.arange(w)
    over = np.where(y < h - 1, y + 1, h - 2)
    below = g.pick(b, 2, over)
    edge = g.cols((x == 0) | (x == w - 1), h)
    side = np.where(x == 0, 1, np.maximum(x - 1, 0))
    other = np.where(x == 0, 1, np.where(x == w - 1, w - 2, x + 1))
    third = g.where("Greater", edge, 0, g.pick(below, 3, other), g.pick(b, 3, other))
    unlike = [g.where("Equal", b, n, 0, 1) for n in (g.pick(b, 3, side), third, below)]
    return [g.where("Greater", g.add(g.add(unlike[0], unlike[1]), unlike[2]), 1, 0, 255)]


_DCT7 = [[1, 1, 1, 2, 1, 1, 1], [-2, -1, 1, 4, 1, -1, -2], [1, -1, -1, 2, -1, -1, 1], [-1, 2, -2, 2, -2, 2, -1]]


def _pp7(g, planes, a):
    """For each pixel a transform of the 7 x 7 around it, of which only the middle pixel is made again, without what is small."""
    v = planes[0]

    def around(size):
        at = np.arange(size)[:, None] + np.arange(-3, 4)
        at = np.where(at < 0, -at - 1, at)
        return np.where(at >= size, 2 * size - 1 - at, at)
    rows = [g.fir(v, 2, around(v.h), np.tile(k, (v.h, 1))) for k in _DCT7]
    scale, root = (4, 5, 4, 10), (2, 3.16227766017)
    total = None
    for i in range(16):
        c = g.fir(rows[i & 3], 3, around(v.w), np.tile(_DCT7[i >> 2], (v.w, 1)))
        if i:
            t = int(root[i & 1] * root[i >> 2 & 1] * a["qp"] * 4 - 1)
            rest = g.sub(c, g.clamp(c, -t, t))
            if a["mode"] == 0:
                c = g.where("Equal", rest, 0, 0, c)
            elif a["mode"] == 1:
                c = rest
            else:  # twice the rest, which is the number itself from 2 * t on
                size = g.max(c, g.mul(c, -1))
                c = g.where("Greater", size, 2 * t, c, g.mul(rest, 2))
        c = g.mul(c, (1 << 16) // (scale[i >> 2] * scale[i & 3]))
        total = c if total is None else g.add(total, c)
    dither = g.plane(_BAYER[np.arange(v.h)[:, None] % 8, np.arange(v.w) % 8])
    return [g.clamp(g.shr(g.add(g.shr(g.add(total, 1 << 11), 12), dither), 6))]


def gaussian(radius, quality):
    """sws_getGaussianVec: a normalized Gauss curve of standard deviation radius."""
    n = int(radius * quality + 0.5) | 1
    middle = (n - 1) * 0.5
    c = [libm("exp")(-(i - middle) * (i - middle) / (2 * radius * radius)) / math.sqrt(2 * radius * math.pi) for i in range(n)]
    total = 0.0
    for v in c:
        total += v
    return [v * (1.0 / total) for v in c]


def _room(v, n, name):
    if min(v.size) < n:
        raise ValueError(f"{name}: a plane of {v.w}x{v.h} for a filter of {n} weights")


def _smartblur(g, planes, a):
    """vf_smartblur.c: a Gauss blur by swscale, and where it changes a pixel by more than the threshold, less of that."""
    v, strength, t = planes[0], float(f32(a["strength"])), a["threshold"]
    vec = [c * strength for c in gaussian(float(f32(a["radius"])), 3.0)]
    vec[len(vec) // 2] += 1.0 - strength
    _room(v, len(vec), "smartblur")
    out = blurred(g, v, vec)
    if not t:
        return [out]
    diff = g.sub(v, out)
    if t > 0:
        up = g.where("Greater", diff, 2 * t, v, g.where("Greater", diff, t, g.add(v, -t), out))
        down = g.where("Greater", diff, -2 * t - 1, g.where("Greater", diff, -t - 1, out, g.add(v, t)), v)
    else:  # t < 0: the first test of each branch is what decides most
        up = g.where("Greater", diff, -t, g.where("Greater", diff, -2 * t, out, g.add(out, -t)), v)
        down = g.where("Greater", diff, t - 1, v, g.where("Greater", diff, 2 * t - 1, g.add(out, t), out))
    return [g.clamp(g.where("Greater", diff, 0, up, down))]


def _sab(g, planes, a):
    """vf_sab.c: the mean of a square around each pixel, weighted by the distance and by how alike a blurred picture is there."""
    v = planes[0]
    radius, pre, strength = (float(f32(a[k])) for k in ("radius", "pre", "strength"))
    n = int(radius * 3.0 + 0.5) | 1
    ahead = gaussian(pre, 3.0)
    _room(v, max(n, len(ahead)), "sab")
    blur = blurred(g, v, ahead)
    colour = gaussian(strength, 5.0)
    table = []
    for i in range(512):
        k = i - 256 + len(colour) // 2
        d = colour[k] if 0 <= k < len(colour) else 0.0
        table.append(int(d / colour[len(colour) // 2] * (1 << 12) + 0.5))
    near = gaussian(radius, 3.0)

    def around(size, o):
        at = np.abs(np.arange(size) + o - n // 2)
        return np.where(at > size - 1, 2 * (size - 1) - at, at)
    rows = [(g.pick(v, 2, around(v.h, j)), g.pick(blur, 2, around(v.h, j))) for j in range(n)]
    total, div = None, None
    for j in range(n):
        for i in range(n):
            weight = int(near[i] * near[j] * (1 << 10) + 0.5)
            if not weight:
                continue
            q, alike = (g.pick(p, 3, around(v.w, i)) for p in rows[j])
            factor = g.mul(g.table(table, g.add(g.sub(blur, alike), 256)), weight)
            term = g.mul(q, factor)
            total = term if total is None else g.add(total, term)
            div = factor if div is None else g.add(div, factor)
    div = g.clamp(div, 1, div.hi)
    return [g.over(g.add(total, g.shr(div, 1)), div, 255)]


def _removelogo(g, planes, a):
    """vf_removelogo.c: each pixel of the logo is the mean of the pixels outside of it in a circle around it."""
    v = planes[0]
    depth = np.asarray(a["depth"], np.int64).reshape(v.h, v.w)
    ys, xs = np.nonzero(depth)
    if not len(ys):
        return [v]
    r = depth[ys, xs]
    most = int(r.max())
    k = (2 * most + 1) ** 2
    if len(ys) * k > 3 << 22:
        raise ValueError(f"removelogo: {len(ys)} pixels of the logo, up to {most} from its edge")
    at, used = np.zeros((len(ys), k), np.int64), np.zeros((len(ys), k), np.int64)
    for n, (y, x, m) in enumerate(zip(ys, xs, r)):
        x0, y0, x1, y1 = max(0, x - m), max(0, y - m), min(v.w - 1, x + m), min(v.h - 1, y + m)
        j, i = np.mgrid[y0:y1 + 1, x0:x1 + 1]
        # the circle is placed where the square begins, not at the pixel
        keep = ((i - x0 - m) ** 2 + (j - y0 - m) ** 2 <= m * m) & (depth[j, i] == 0)
        got = (j * v.w + i)[keep]
        at[n, :len(got)] = got
        used[n, :len(got)] = 1
    wide = max(1, int(used.sum(1).max()))
    at, used = at[:, :wide], used[:, :wide]
    ones = (np.arange(wide)[None], np.ones((1, wide), int))
    total = g.fir(g.mul(g.taken(v, g.plane(at)), g.plane(used)), 3, *ones)
    count = used.sum(1)
    count_of = g.rows(np.maximum(count, 1), 1)
    means = g.over(g.add(total, g.rows(count // 2, 1)), count_of, 255)
    means = g.where("Greater", g.rows(count, 1), 0, means, 255)
    rank = np.zeros((v.h, v.w), int)
    rank[ys, xs] = np.arange(len(ys))
    return [g.where("Greater", g.plane(depth), 0, g.taken(means, g.plane(rank)), v)]


def _nlmeans(g, planes, a):
    """The mean of the pixels up to r away, each with a weight by how much the pixels around it are like those around this one."""
    v, p, r = planes[0], a["patch"], a["reach"]
    h, w = v.size
    scale = 1. / (float(a["h"]) * float(a["h"]))
    most, exp = int(math.log(255.) / scale), libm("exp")
    weights = np.array([exp(-i * scale) for i in range(most)] + [0], dtype=f32)
    y, x = np.arange(-p, h + p), np.arange(-p, w + p)

    def cut(at, size):
        return np.clip(at, 0, size - 1)
    here = _pick2(g, v, cut(y, h), cut(x, w))
    sides = [(dy, dx) for dy in range(r + 1) for dx in range(-r, r + 1) if (dy, dx) > (0, 0)]
    unlike = {}
    for dy, dx in sides:
        d = g.sub(_pick2(g, v, cut(y + dy, h), cut(x + dx, w)), here)
        d = g._new(d, 0, 65025, "Mul", d, d)
        for axis, size in ((2, h), (3, w)):
            d = _box(g, d, axis, np.arange(size), 2 * p + 1)
        d = g.clamp(d, 0, most)
        unlike[dy, dx] = d
    total = weight = None
    for dy, dx in [(-dy, -dx) for dy, dx in reversed(sides)] + sides:
        rows, cols = np.arange(h) + dy, np.arange(w) + dx
        # of two pixels, each is as unlike the other
        d = unlike[dy, dx] if (dy, dx) in unlike else _pick2(g, unlike[-dy, -dx], cut(rows, h), cut(cols, w))
        if dy:  # what is outside has no weight
            d = g.max(d, g.rows(np.where((rows < 0) | (rows >= h), most, 0), w))
        if dx:
            d = g.max(d, g.cols(np.where((cols < 0) | (cols >= w), most, 0), h))
        k = g.real_table(weights, d)
        t = k * g.real(_pick2(g, v, cut(rows, h), cut(cols, w)))
        weight, total = (k, t) if total is None else (weight + k, total + t)
    return [((total + g.real(v)) / (weight + f32(1)) + f32(.5)).byte()]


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
            t = g.pick(sums[k], axis, np.minimum(at, size - 1))
            total, at = t if total is None else g.add(total, t), at + k
    return total


# --- wavelets

_LOW = [0.037828455506995, -0.023849465019380, -0.110624404418423, 0.377402855612654, 0.852698679009403]
_HIGH = [-0.064538882628938, 0.040689417609558, 0.418092273222212, -0.788485616405664]
_ANALYSIS = [[f32(c) for c in (*k, *k[-2::-1])] for k in (_LOW, _HIGH)]
_BACK = [[f32(c) for c in (*k, *k[-2::-1])] for k in ([-0.064538882628938, -0.040689417609558, 0.418092273222212, 0.788485616405664],
                                                     [-0.037828455506995, -0.023849465019380, 0.110624404418423, 0.377402855612654, -0.852698679009403])]
_PAD = 10


def _extended(n, left, right):
    """Which of n numbers are at the places of ffmpeg's buffer, in which they start at 10; -1: none of them."""
    at = np.full(n + 2 * _PAD + 40, -1)
    at[_PAD:_PAD + n] = np.arange(n)
    first, last = _PAD, _PAD - 1 + n
    end = last
    if left == 2:
        first -= 1
        at[first] = at[_PAD]
    if right == 2:
        last += 1
        at[last] = at[end]
    for i in range(first):
        first -= 1
        at[first] = at[_PAD + 1 + i]
    for i in range(2 * _PAD - 1 + n - last):
        last += 1
        at[last] = at[end - 1 - i]
    return at


def _lines(g, v, axis, terms):
    """For each row (or column) the sum of its terms (place, weight), from the first to the last, of images: [(image, terms)]"""
    total = None
    for image, lines in terms:
        for k in range(max(map(len, lines))):
            at = [line[k][0] if k < len(line) else 0 for line in lines]
            weights = np.array([line[k][1] if k < len(line) else 0 for line in lines], dtype=f32)
            assert min(at) >= 0
            t = g.pick(image, axis, at)
            if (weights == weights[0]).all():
                t = t * weights[0]
            else:
                t = t * (g.real_rows(weights, t.w, f32) if axis == 2 else g.real_cols(weights, t.h, f32))
            total = t if total is None else total + t
    return total


def _split(g, v, axis):
    n = (v.h, v.w)[axis - 2]
    at, low = _extended(n, 1, 1), (n + 1) // 2
    return [_lines(g, v, axis, [(v, [[(at[2 * i + first + j], c) for j, c in enumerate(k)] for i in range(count)])])
            for k, first, count in ((_ANALYSIS[0], 6, low), (_ANALYSIS[1], 8, n // 2))]


def _join(g, low, high, axis):
    n = sum((v.h, v.w)[axis - 2] for v in (low, high))
    even, end = n % 2 == 0, (n + 2 >> 1) + 11
    out = []
    for v, start, k, at in ((low, 9, _BACK[0], _extended((n + 1) // 2, 1, 2 if even else 1)), (high, 8, _BACK[1], _extended(n // 2, 2, 1 if even else 2))):
        lines = [[] for _ in range(n)]
        for i in range(start, end):
            for j, c in enumerate(k):
                place = 2 * i - 13 + j - _PAD
                if 0 <= place < n:
                    lines[place].append((at[i], c))
        out.append((v, lines))
    return _lines(g, None, axis, out)


def _vaguedenoiser(g, planes, a):
    """Wavelets; of each number that is not above the threshold only a part stays."""
    v, steps = planes[0], a["steps"]
    threshold, percent = f32(a["threshold"]), f32(a["percent"])
    part = percent * f32(.01)
    frac = f32(1) - part

    def less(b):
        size = b.max(b * f32(-1))
        if a["method"] == 0:
            return g.real_above(size, threshold, b, b * frac)
        if a["method"] == 1:
            rest = size - threshold * f32(.01) * percent
            return g.real_above(size, threshold, g.real_above(b, 0, rest, rest * f32(-1)), b * frac)
        square = size.square().max(threshold * threshold)  # the maximum changes nothing where it is used
        return g.real_above(size, threshold, b * ((square - threshold * threshold * part) / square), b * frac)
    low, bands = g.real(v), []
    for _ in range(steps):
        left, right = _split(g, low, 3)
        (low, down), (side, both) = _split(g, left, 2), _split(g, right, 2)
        bands.append([less(b) for b in (down, side, both)])
    low = less(low)
    for down, side, both in reversed(bands):
        low = _join(g, _join(g, low, down, 2), _join(g, side, both, 2), 3)
    return [(low + f32(.5)).byte()]


_R2 = float(np.sqrt(2))
_FORTH = [[c * _R2 for c in (0.6029490182363579, 0.2668641184428723, -0.07822326652898785, -0.01686411844287495, 0.02674875741080976)],
          [c / _R2 for c in (1.115087052456994, -0.5912717631142470, -0.05754352622849957, 0.09127176311424948)]]
_THERE = [[c / _R2 for c in (1.115087052456994, 0.5912717631142470, -0.05754352622849957, -0.09127176311424948)],
          [c * _R2 for c in (0.6029490182363579, -0.2668641184428723, -0.07822326652898785, 0.01686411844287495, 0.02674875741080976)]]


def _owdenoise(g, planes, a):
    """Wavelets of the image from each of its places: all bands have its size, and their steps grow."""
    v, strength = planes[0], float(a["strength"])

    def mirror(at, n):
        at, last = at.copy(), n - 1
        for i, k in enumerate(at):
            while last[i] and not 0 <= k <= last[i]:
                k = -k
                if k < 0:
                    k += 2 * last[i]
            at[i] = k if last[i] else 0
        return at

    def taps(p, axis, step, k):
        """In doubles, but two pixels are added as floats."""
        size = np.arange((p.h, p.w)[axis - 2])
        first, place = size % step, size // step
        n = (len(size) - first + step - 1) // step
        total = p.to(f64) * k[0]
        for i in range(1, len(k)):
            t = g.pick(p, axis, mirror(place - i, n) * step + first) + g.pick(p, axis, mirror(place + i, n) * step + first)
            total = total + t.to(f64) * k[i]
        return total

    def split(p, axis, step):
        return [taps(p, axis, step, k).to(f32) for k in _FORTH]

    def join(low, high, axis, step):
        return ((taps(low, axis, step, _THERE[0]) + taps(high, axis, step, _THERE[1])) * .5).to(f32)

    def less(b):
        b = b.to(f64)
        return (b - b.clip(-strength, strength)).to(f32)
    low, bands = g.real(v), []
    for i in range(a["depth"]):
        left, right = split(low, 3, 1 << i)
        (low, down), high = split(left, 2, 1 << i), split(right, 2, 1 << i)
        bands.append([less(b) for b in (down, *high)])
    for i in reversed(range(a["depth"])):
        down, side, both = bands[i]
        low = join(join(low, down, 2, 1 << i), join(side, both, 2, 1 << i), 3, 1 << i)
    dither = g.real(g.plane(_BAYER.T[np.arange(v.h)[:, None] % 8, np.arange(v.w) % 8]), f64)
    return [(low.to(f64) + dither * (1. / 64) + 1. / 128).byte()]


# --- dctdnoiz (vf_dctdnoiz.c), blocks of 8 at every place

_D = tuple(f32(v) for v in (0.353553390593274, 0.461939766255643, 0.191341716182545, 0.707106781186547, 1.38703984532215, 0.275899379282943,
                            1.17587560241936, 0.785694958387102, 1.4142135623731, 1.30656296487638, 0.541196100146197))


def _fdct8(s):
    a, b, c, d, e, f, g, h, _, _, _ = _D
    x00, x01, x02, x03 = s[0] + s[7], s[1] + s[6], s[2] + s[5], s[3] + s[4]
    x04, x05, x06, x07 = s[0] - s[7], s[1] - s[6], s[2] - s[5], s[3] - s[4]
    x08, x09, x0a, x0b = x00 + x03, x01 + x02, x00 - x03, x01 - x02
    x0c = x04 * e + x07 * f
    x0d = x05 * g + x06 * h
    x0e = x05 * -h + x06 * g
    x0f = x04 * f - x07 * e
    x10, x11 = (x0c - x0d) * a, (x0e - x0f) * a
    return [(x08 + x09) * a, (x0c + x0d) * a, x0a * b + x0b * c, (x10 - x11) * d, (x08 - x09) * a, (x10 + x11) * d,
            x0a * c - x0b * b, (x0e + x0f) * a]


def _idct8(s):
    """For each place of the eight, the terms that the C adds to what is there, one after the other (the sign with the term)."""
    a, _, _, d, e, f, g, h, i, j, k = _D
    x00 = s[0] * i
    x01 = s[1] * e + s[7] * f
    x02 = s[2] * j + s[6] * k
    x03 = s[3] * g + s[5] * h
    x04 = s[4] * i
    x05 = s[3] * -h + s[5] * g
    x06 = s[2] * k - s[6] * j
    x07 = s[1] * -f + s[7] * e
    x09, x0a, x0b, x0c, x0d = x00 + x04, x01 + x03, x02 * i, x00 - x04, x01 - x03
    x0e, x0f, x10 = (x09 - x0b) * a, (x0c + x0d) * a, (x0c - x0d) * a
    x11, x12, x13 = x06 * i, x05 + x07, x05 - x07
    x14, x15, x16 = (x11 + x12) * a, (x11 - x12) * a, x13 * f32(0.5)
    top, side = (x09 + x0b) * f32(0.25), x0a * a
    return [[(1, top), (1, side)], [(1, (x0f + x15) * d)], [(1, (x0f - x15) * d)], [(1, (x0e + x16) * d)],
            [(1, (x0e - x16) * d)], [(1, (x10 - x14) * d)], [(1, (x10 + x14) * d)], [(1, top), (-1, side)]]


def _dctdnoiz(g, planes, a):
    """Red, green and blue (in that order) through a transform of their three values, then every block of 8x8 pixels through its
    DCT, its small coefficients made 0, and back: a pixel is the mean of what its blocks say of it, added in the order of the
    blocks, which is that of one thread, and of any number of them."""
    th = f32(int(f32(float(f32(a["sigma"])) * 3.)))
    r, gr, b = (g.real(v) for v in planes)
    c3 = [f32(v) for v in (0.5773502691896258, 0.7071067811865475, -0.7071067811865475, 0.4082482904638631, -0.8164965809277261)]
    mixed = [r * c3[0] + gr * c3[0] + b * c3[0], r * c3[1] + b * c3[2], r * c3[3] + gr * c3[4] + b * c3[3]]
    h, w = planes[0].h, planes[0].w
    bh, bw = h - 7, w - 7
    rows, cols = np.arange(h), np.arange(w)
    # how many blocks cover a pixel, down and across
    ny = np.minimum(rows, bh - 1) - np.maximum(rows - 7, 0) + 1
    nx = np.minimum(cols, bw - 1) - np.maximum(cols - 7, 0) + 1
    weight = g.real_plane((1. / (np.outer(ny, nx))).astype(f32))
    inside = [(g.real_rows(((rows >= k) & (rows - k < bh)).astype(f32), w, f32), g.real_cols(((cols >= k) & (cols - k < bw)).astype(f32), h, f32))
              for k in range(8)]
    zero = g.real_plane(np.zeros((h, w), f32))
    done = []
    for p in mixed:
        across = _fdct8([g.pick(p, 3, range(k, bw + k)) for k in range(8)])
        freq = [_fdct8([g.pick(across[k], 2, range(j, bh + j)) for j in range(8)]) for k in range(8)]  # freq[k][j]: column k, row j
        def small(t):  # 0 where |t| < th
            inner = g.op("Where", g.op("Greater", t.name, g.const(-th, f32)), g.const(f32(0), f32), t.name)
            return t._made(g.op("Where", g.op("Greater", g.const(th, f32), t.name), inner, t.name), t.lo, t.hi)
        kept = [[small(t) for t in col] for col in freq]
        # rows: kept[k][j] for the 8 k of a row j, then the columns of what that makes
        half = [[None] * 8 for _ in range(8)]
        for j in range(8):
            for c, terms in enumerate(_idct8([kept[k][j] for k in range(8)])):
                got = terms[0][1]
                for sign, t in terms[1:]:
                    got = got + t if sign > 0 else got - t
                half[c][j] = got
        back = [_idct8(half[c]) for c in range(8)]  # back[c][r]: the terms for the pixel in column c and row r of the block
        total = zero
        for r_ in range(7, -1, -1):  # the block above comes first, then the block to the left
            for c in range(7, -1, -1):
                for sign, t in back[c][r_]:
                    t = g.pick(g.pick(t, 2, np.clip(rows - r_, 0, bh - 1)), 3, np.clip(cols - c, 0, bw - 1))
                    t = t * inside[r_][0] * inside[c][1]
                    total = total + t if sign > 0 else total - t
        done.append(total * weight)
    x, y, z = done
    out = [x * c3[0] + y * c3[1] + z * c3[3], x * c3[0] + z * c3[4], x * c3[0] + y * c3[2] + z * c3[3]]
    return [g.clamp(v.int()) for v in out]


def _hqdn3d(g, planes, a):
    """vf_hqdn3d.c. A pixel is byte * 256 + 127, and lowpass(before, now) is now + table[(before - now) >> 4]. Along each row,
    then down the columns (but not from LOAD(0) of the first pixel of a row, which only row 0 puts through the filter), then
    from the frame before. A plane, then the state of its pixels as low and high bytes; those are answered again behind the result."""
    p, low, high = planes
    spatial, temporal = a["spatial"], a["temporal"]
    cur = g.add(g.mul(p, 256), 127)
    # the first pixel of the first row, which alone at its place has been through the filter once before the row's recursion
    corner = g.striped([1] + [0] * (p.h - 1), 1)
    if p.w > 1:
        corner = g.beside(corner, g.flat(p.h, p.w - 1, 0))
    at = g.where("Greater", corner, 0, g.add(cur, spatial[4096]), cur)
    line = g.recur(g.recur(at, 3, spatial), 2, spatial)
    before = g.add(low, g.mul(high, 256))
    before = g.where("Greater", g.add(low, high), 0, before, cur)
    d = g.shr(g.add(g.add(before, g.mul(line, -1)), 65536), 4)
    made = g.add(line, g.table(temporal, d))
    made = g.clamp(made, 0, 65535)
    top = g.shr(made, 8)
    return [top, g.clamp(g.sub(made, g.mul(top, 256))), top]


WRITTEN = {
    "hqdn3d": (("spatial", "temporal"), _hqdn3d),
    "dctdnoiz": (("sigma",), _dctdnoiz),
    "bitplanenoise": (("bit",), _bitplanenoise),
    "pp7": (("qp", "mode"), _pp7),
    "smartblur": (("radius", "strength", "threshold"), _smartblur),
    "sab": (("radius", "pre", "strength"), _sab),
    "removelogo": (("depth",), _removelogo),
    "nlmeans": (("h", "patch", "reach"), _nlmeans),
    "vaguedenoiser": (("threshold", "method", "steps", "percent"), _vaguedenoiser),
    "owdenoise": (("depth", "strength"), _owdenoise),
}
