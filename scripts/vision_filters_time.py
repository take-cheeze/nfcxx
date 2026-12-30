"""ffmpeg filters over time as exact arithmetic on planes (scripts/vision_ints.py): operators of the domain nfcxx.ffmpeg.

Their inputs are the same plane of frames that come one after the other. scripts/vision_ffmpeg_time.py says of which ones, and
what that has to do with the frames of a video. Each is what libavfilter 6.1.1 computes for 8 bits; nothing here is proved:
tests/lean-pathb/vision/front.py compares it with ffmpeg.
"""
import functools

import numpy as np

from vision_filters import _clip, _distance, _join, _overlay


def _pick(g, planes, a):
    """Rows and columns by their numbers ([-1]: all) of images one below the other."""
    v = _join(g, 2, planes)
    for axis, index in ((2, a["rows"]), (3, a["cols"])):
        if list(index) != [-1]:
            v = g.pick(v, axis, index)
    return [v]


def _mean(g, planes, a):
    return [g.div(g.sum([(v, 1) for v in planes], len(planes) // 2), len(planes))]


def _lines(g, whole, parts, first):
    """The rows of an image, in which those from number `first` on, every other one, are made: parts are these from top to bottom."""
    n = np.arange(whole.h)
    made = _join(g, 2, parts)
    assert made.h == len(n[first::2])
    return g.pick(g.stack(whole, made), 2, np.where(n % 2 == first, whole.h + n // 2, n))


def _yadif(g, planes, a):
    """The frame before, this one, the next one. made: the first of the rows that are interpolated; second: whether for the
    second field of the frame; spatial: with the check of the rows two above and below."""
    prev, cur, after = planes
    h, w = cur.size
    if h < 3 or w < 3:
        raise ValueError(f"yadif: {w}x{h}")
    prev2, next2 = (cur, after) if a["second"] else (prev, cur)

    def lines(rows, spatial):
        up = np.where(rows > 0, -1, 1)
        down = np.where(rows + 1 < h, 1, -1)
        above, below = (lambda v: g.pick(v, 2, rows + up)), (lambda v: g.pick(v, 2, rows + down))
        c, e, p2, n2 = above(cur), below(cur), g.pick(prev2, 2, rows), g.pick(next2, 2, rows)
        d = g.shr(g.add(p2, n2), 1)
        near = [g.shr(g.add(_distance(g, above(v), c), _distance(g, below(v), e)), 1) for v in (prev, after)]
        diff = g.max(g.max(g.shr(_distance(g, p2, n2), 1), near[0]), near[1])
        pred = g.shr(g.add(c, e), 1)
        if w > 6:
            x = np.arange(3, w - 3)

            def at(j):
                """Of the pixels in the direction j: their distance, and their mean."""
                a3, b3 = ([g.pick(v, 3, x + s * j + i) for i in (-1, 0, 1)] for v, s in ((c, 1), (e, -1)))
                return g.sum([(_distance(g, p, q), 1) for p, q in zip(a3, b3)]), g.shr(g.add(a3[1], b3[1]), 1)
            score, mid = at(0)
            score = g.add(score, -1)
            for j in (-1, 1):
                (s1, p1), (s2, p2_) = at(j), at(2 * j)
                p2_, s2 = g.where("Greater", s1, s2, p2_, p1), g.min(s1, s2)
                mid = g.where("Greater", score, s1, p2_, mid)
                score = g.where("Greater", score, s1, s2, score)
            pred = g.beside(g.pick(pred, 3, range(3)), mid, g.pick(pred, 3, range(w - 3, w)))
        if spatial:
            b, f = (g.shr(g.add(g.pick(prev2, 2, rows + 2 * k), g.pick(next2, 2, rows + 2 * k)), 1) for k in (up, down))
            de, dc, bc, fe = g.sub(d, e), g.sub(d, c), g.sub(b, c), g.sub(f, e)
            most = g.max(g.max(de, dc), g.min(bc, fe))
            least = g.min(g.min(de, dc), g.max(bc, fe))
            diff = g.max(g.max(diff, least), g.mul(most, -1))
        return g.clamp(g.max(g.min(pred, g.add(d, diff)), g.sub(d, diff)))
    return [_by_kind(g, cur, a["made"], lambda y: bool(a["spatial"] and y != 1 and y + 2 != h), lines)]


def _by_kind(g, cur, made, kind, lines):
    """The image with every other row from `made` on interpolated: lines(rows, kind) for the rows next to each other of one kind."""
    rows, parts = np.arange(made, cur.h, 2), []
    kinds = [kind(int(y)) for y in rows]
    i = 0
    while i < len(rows):
        j = i
        while j < len(rows) and kinds[j] == kinds[i]:
            j += 1
        parts.append(lines(rows[i:j], kinds[i]))
        i = j
    return _lines(g, cur, parts, made) if parts else cur


def _bwdif(g, planes, a):
    """As yadif. intra: of this frame alone, as at the ends of a video; "inner": but not where a row three away is missing."""
    prev, cur, after = planes
    h = cur.h
    prev2, next2 = (cur, after) if a["second"] else (prev, cur)

    def lines(rows, kind):
        up, down = np.where(rows > 0, -1, 1), np.where(rows + 1 < h, 1, -1)
        c, e = g.pick(cur, 2, rows + up), g.pick(cur, 2, rows + down)
        if kind == "intra":
            up3, down3 = np.where(rows > 2, -3, 1), np.where(rows + 3 < h, 3, -1)
            far = g.add(g.pick(cur, 2, rows + up3), g.pick(cur, 2, rows + down3))
            return g.clamp(g.shr(g.sum([(g.add(c, e), 5077), (far, -981)]), 13))
        p2, n2 = g.pick(prev2, 2, rows), g.pick(next2, 2, rows)
        both = g.add(p2, n2)
        d = g.shr(both, 1)
        old = _distance(g, p2, n2)
        near = [g.shr(g.add(_distance(g, g.pick(v, 2, rows + up), c), _distance(g, g.pick(v, 2, rows + down), e)), 1) for v in (prev, after)]
        still = g.max(g.max(g.shr(old, 1), near[0]), near[1])
        diff = still

        def two(k):
            return [g.add(g.pick(prev2, 2, rows + s * k), g.pick(next2, 2, rows + s * k)) for s in (-1, 1)]
        if kind != "edge":
            b, f = (g.sub(g.shr(v, 1), q) for v, q in zip(two(2), (c, e)))
            dc, de = g.sub(d, c), g.sub(d, e)
            most, least = g.max(g.max(de, dc), g.min(b, f)), g.min(g.min(de, dc), g.max(b, f))
            diff = g.max(g.max(diff, least), g.mul(most, -1))
        if kind == "line":
            far = g.add(g.pick(cur, 2, rows - 3), g.pick(cur, 2, rows + 3))
            high = g.shr(g.sum([(both, 5570), (g.add(*two(2)), -3801), (g.add(*two(4)), 1016)]), 2)
            flat = g.add(c, e)
            r = g.where("Greater", _distance(g, c, e), old, g.shr(g.add(high, g.sum([(flat, 4309), (far, -213)])), 13),
                        g.shr(g.sum([(flat, 5077), (far, -981)]), 13))
        else:
            r = g.shr(g.add(c, e), 1)
        r = g.clamp(g.max(g.min(r, g.add(d, diff)), g.sub(d, diff)))
        return g.where("Equal", still, 0, d, r)

    def kind(y):
        if a["intra"] == "all" or a["intra"] == "inner" and 3 <= y < h - 3:
            return "intra"
        if y < 4 or y + 5 > h:
            return "edge" if y < 2 or y + 3 > h else "checked"
        return "line"
    return [_by_kind(g, cur, a["made"], kind, lines)]


def _w3fdif(g, planes, a):
    """This frame, and the one that the other field is taken from."""
    cur, other = planes
    rows = np.arange(a["made"], cur.h, 2)
    low, high = (((-852, 17236, 17236, -852), (1016, -3801, 5570, -3801, 1016)) if a["complex"] else ((16384, 16384), (-2048, 4096, -2048)))

    def part(v, weights):
        at = rows[:, None] + 1 + 2 * np.arange(len(weights)) - len(weights)
        at = np.where(at < 0, at % 2, np.where(at >= cur.h, cur.h - 1 - (cur.h - 1 - at) % 2, at))
        return g.fir(v, 2, at, np.tile(weights, (len(rows), 1)))
    if not len(rows):
        return [cur]
    s = g.add(g.add(part(cur, low), part(cur, high)), part(other, high))
    return [_lines(g, cur, [g.shr(g.clamp(s, 0, 255 << 15), 15)], a["made"])]


def _kerndeint(g, planes, a):
    """The frame before and this one. made: the first of the rows that are interpolated where something moves by more than the
    threshold; all: everywhere; alone: the frame before is 0; range: that of the result; color: that instead of it, or -1."""
    prev, cur = planes
    h, m = cur.h, a["made"]
    if h < 10 or h % 2:
        raise ValueError(f"kerndeint: a plane of {h} rows")
    rows = np.arange(4 + m, h - 5 + m, 2)
    p, c = ({k: g.pick(v, 2, rows + k) for k in range(-2, 3)} for v in (prev, cur))
    s = [(c[-1], 8), (c[1], 8)] + ([] if a["alone"] else [(p[0], 2), (p[-2], -1), (p[2], -1)])
    if a["two_way"]:
        s += [(c[0], 2), (c[-2], -1), (c[2], -1)]
    r = g.clamp(g.shr(g.sum(s), 4), *a["range"]) if a["color"] < 0 else g.flat(len(rows), cur.w, a["color"])
    if not a["all"]:
        moved = g.max(g.max(_distance(g, p[-1], c[-1]), _distance(g, p[0], c[0])), _distance(g, p[1], c[1]))
        r = g.where("Greater", moved, a["threshold"], r, c[0])
    # the first two and the last two of these rows are those next to them
    n = np.arange(h)
    out = np.where(n % 2 == m, n + 1 - 2 * m, n)
    out[rows] = h + np.arange(len(rows))
    return [g.pick(g.stack(cur, r), 2, out)]


def _amplify(g, planes, a):
    """The frames around the one in the middle, in the order of time."""
    mid = g.real(planes[len(planes) // 2])
    d = mid - g.real(g.sum([(v, 1) for v in planes])) * (np.float32(1) / np.float32(len(planes)))
    size = d.max(d * -1)
    more = (d * a["factor"]).clip(-a["low"], a["high"])
    r = (mid + more).nearest()
    r = g.above(size, a["tolerance"], r, planes[len(planes) // 2])
    return [g.above(a["threshold"], size, r, planes[len(planes) // 2])]


def _fade(g, planes, a):
    """A plane, and the number of its frame as four bytes, the least first. In the frames before number `first` the factor is 0, from
    number `done` on 65535, and between them (n * step - base) * per / over rounded down; turn: the other way around. A pixel p becomes
    (p - colour) * factor / 65536 and the colour, with `half` to round, unless the factor is 65535."""
    v, number = planes
    n = None
    for i in range(4):
        byte = g.mul(g.long(g.pick(number, 3, [i])), 1 << 8 * i)
        n = byte if n is None else g.add(n, byte)
    n = g.clamp(n, 0, a["done"])
    f = g.clamp(g.div(g.mul(g.add(g.mul(n, a["step"]), -a["base"]), a["per"]), a["over"]), 0, 65535)
    f = g.where("Greater", n, a["done"] - 1, 65535, g.where("Greater", n, a["first"] - 1, f, 0))
    f = g.short(f)
    if a["turn"]:
        f = g.add(g.mul(f, -1), 65535)
    f = g.pick(g.pick(f, 2, [0] * v.h), 3, [0] * v.w)
    c = a["colour"]
    made = g.clamp(g.shr(g.add(g.mul(g.add(v, -c), f), c * 65536 + a["half"]), 16))
    return [g.where("Equal", f, 65535, v, made)]


def _deflicker(g, planes, a):
    """The luma of this frame and of those after it. This one is multiplied by the mean of their mean levels over its own, in
    float32 and in their order: the arithmetic mean, the harmonic or the quadratic one. A frame of zeros stays one."""
    h, w = planes[0].size
    n = len(planes)
    sums = [g.pick(g.pick(g.cumsum(g.cumsum(p, 3), 2), 2, [h - 1]), 3, [w - 1]) for p in planes]
    first = g.real(g.max(sums[0], g.flat(1, 1, 1))) / (w * h)
    level = [g.real(s) / (w * h) for s in sums]
    if a["mode"] == "hm":
        least = functools.reduce(g.min, sums)
        level = [g.real(g.max(s, g.flat(1, 1, 1))) / (w * h) for s in sums]
        level = [(v * 0 + 1) / v for v in level]
    elif a["mode"] == "qm":
        level = [v.square() for v in level]
    total = functools.reduce(lambda s, v: s + v, level)
    if a["mode"] == "hm":
        total = g.real_above(g.real(least), 0.5, (total * 0 + n) / total, 0)
    else:
        total = total / n
        if a["mode"] == "qm":
            total = total.sqrt()
    f = g.pick(g.pick(total / first, 2, [0] * h), 3, [0] * w)
    return [(g.real(planes[0]) * f).byte()]


def _atadenoise(g, planes, a):
    """The frames around the one in the middle, in the order of time. It is averaged with those before and after it, up to the first
    that differs by more than thresholds[0], or with which the differences sum to more than thresholds[1]."""
    r = len(planes) // 2
    cur = planes[r]
    one = g.flat(cur.h, cur.w, 1)
    count, total = one, cur
    before, behind = [one, cur, None], [one, cur, None]

    def step(on, side, v):
        """Whether it goes on past v, a number that is 1 or 0, with what `side` has seen."""
        d = _distance(g, cur, v)
        side[2] = d if side[2] is None else g.add(side[2], d)
        on = g.where("Greater", d, a["thresholds"][0], 0, on)
        return g.where("Greater", side[2], a["thresholds"][1], 0, on)

    def use(on, v):
        nonlocal count, total
        count, total = g.add(count, on), g.add(total, g.mul(v, on))
    pairs = [(planes[r - 1 - i], planes[r + 1 + i]) for i in range(r)]
    if a["serial"]:
        for side, own in enumerate((before, behind)):
            on = one
            for p in pairs:
                on = step(on, own, p[side])
                use(on, p[side])
    else:
        on = one
        for p in pairs:
            for own, v in zip((before, behind), p):
                on = step(on, own, v)
                use(on, v)
    # below 2^16 the quotient of floats is no less than the next whole number only if it is that
    return [(g.real(g.add(total, g.shr(count, 1))) / g.real(count)).byte()]


def _mean_of_near(g, cur, before, after, near):
    """The mean with the one of the two that is nearer, where `near` (a number that is 1 or 0) says so."""
    first = g.where("Greater", _distance(g, cur, after), _distance(g, cur, before), before, after)
    return g.where("Equal", near, 0, cur, g.shr(g.add(g.add(cur, first), 1), 1))


def _dotcrawl(g, planes, a):
    """The two frames before, this one, the two next ones."""
    v = planes[2]
    if min(v.size) < 3:
        return [v]
    rows, cols = np.arange(1, v.h - 1), np.arange(1, v.w - 1)
    p0, p1, cur, p3, p4 = (g.pick(g.pick(p, 2, rows), 3, cols) for p in planes)

    def bent(axis):
        a_, b = (g.pick(g.pick(v, 2, rows + (k if axis == 2 else 0)), 3, cols + (k if axis == 3 else 0)) for k in (-1, 1))
        s = g.sum([(a_, 1), (b, 1), (cur, -2)])
        return g.max(s, g.mul(s, -1))
    near = g.where("Greater", g.max(bent(2), bent(3)), a["spatial"], 1, 0)
    still = g.max(g.max(_distance(g, cur, p0), _distance(g, cur, p4)), _distance(g, p1, p3))
    near = g.where("Greater", still, a["temporal"], 0, near)
    return _overlay(g, [v, _mean_of_near(g, cur, p1, p3, near)], {"x": 1, "y": 1})


def _rainbows(g, planes, a):
    p0, p1, cur, p3, p4 = planes
    still = g.max(g.max(_distance(g, cur, p0), _distance(g, cur, p4)), _distance(g, p1, p3))
    near = g.where("Greater", g.min(_distance(g, cur, p1), _distance(g, cur, p3)), a["least"], 1, 0)
    return [_mean_of_near(g, cur, p1, p3, g.where("Greater", still, a["temporal"], 0, near))]


def _lowpass(g, planes, a):
    """tinterlace's, of every other row from `first` on: linear, or complex."""
    v, far = planes[0], a["complex"]
    rows = np.arange(a["first"], v.h, 2)
    n, i = len(rows), np.arange(len(rows))
    up = np.where(i <= far, 0, -1)
    down = np.where((i > far) & (n - i <= 1 + far), 0, 1)
    up, down = up if v.h > 1 else 0 * up, down if v.h > 1 else 0 * down

    def at(d):
        return g.pick(v, 2, _clip(rows + d, v.h))
    c, near = at(0), g.add(at(up), at(down))
    if not far:
        return [g.shr(g.sum([(c, 2), (near, 1)], 1), 2)]
    r = g.clamp(g.shr(g.sum([(c, 6), (near, 2), (at(2 * up), -1), (at(2 * down), -1)], 4), 3))
    return [g.where("Greater", near, g.mul(c, 2), g.max(r, c), g.min(r, c))]


def _super2xsai(g, planes, a):
    """Three planes, whose pixels are compared as one colour. Its means are those of the bytes: none carries into the next one."""
    h, w = planes[0].size
    rows = [_clip(np.arange(h) + d, h) for d in (-1, 0, 1, 2)]
    cols = [_clip(np.arange(w) + d, w) for d in (-1, 0, 1, 2)]

    def view(v):
        return [[g.pick(g.pick(v, 2, r), 3, c) for c in cols] for r in rows]
    parts = [view(v) for v in planes]
    # with the pixels past the edges, so that two pixels at the same distance are one comparison wherever they are
    wide = [g.pick(g.pick(v, 2, _clip(np.arange(-1, h + 2), h)), 3, _clip(np.arange(-1, w + 2), w)) for v in planes]
    compared = {}

    def same(p, q):
        """1 or 0."""
        (r, c), (y, x) = sorted((divmod(p, 10), divmod(q, 10)))
        down, right = y - r, x - c
        left = max(0, -right)
        if (down, right) not in compared:
            n, m = h + 3 - down, w + 3 - abs(right)
            ends = [[g.pick(g.pick(v, 2, np.arange(n) + i), 3, np.arange(m) + j) for v in wide] for i, j in ((0, left), (down, left + right))]
            compared[down, right] = all_(*[g.where("Equal", a, b, 1, 0) for a, b in zip(*ends)])
        return g.pick(g.pick(compared[down, right], 2, np.arange(h) + r), 3, np.arange(w) + c - left)

    def all_(*bits):
        s = bits[0]
        for b in bits[1:]:
            s = g.min(s, b)
        return s

    def no(b):
        return g.sub(g.flat(h, w, 1), b)

    def pixel(v, p):
        return v[p // 10][p % 10]

    def mean(*ps):
        n = len(ps)
        return [g.shr(g.sum([(pixel(v, p), 1) for p in ps]), 1 if n == 2 else 2) for v in parts]

    def if_(bit, yes, else_):
        return [g.where("Equal", bit, 1, y, n) for y, n in zip(yes, else_)]

    def one(p):
        return [pixel(v, p) for v in parts]
    up, down = same(21, 12), same(11, 22)  # the two diagonals
    votes = None
    for p, q in ((10, 31), (20, 1), (32, 23), (2, 13)):
        r = g.sub(no(all_(same(12, p), same(12, q))), no(all_(same(11, p), same(11, q))))
        votes = r if votes is None else g.add(votes, r)
    both = [g.where("Greater", votes, 0, y, g.where("Greater", g.mul(votes, -1), 0, x, m)) for x, y, m in zip(one(11), one(12), mean(11, 12))]
    e = same
    low = if_(all_(e(12, 22), e(22, 31), no(e(21, 32)), no(e(22, 30))), mean(22, 22, 22, 21),
              if_(all_(e(11, 21), e(21, 32), no(e(31, 22)), no(e(21, 33))), mean(21, 21, 21, 22), mean(21, 22)))
    high = if_(all_(e(12, 22), e(12, 1), no(e(11, 2)), no(e(12, 0))), mean(12, 12, 12, 11),
               if_(all_(e(11, 21), e(11, 2), no(e(1, 12)), no(e(11, 3))), mean(12, 11, 11, 11), mean(11, 12)))
    right = []
    for flat in (high, low):
        r = if_(all_(up, down), both, flat)
        right.append(if_(all_(up, no(down)), one(21), if_(all_(down, no(up)), one(11), r)))
    m = mean(21, 11)

    def either(a_, b):
        return g.max(a_, b)
    left_low = if_(either(all_(down, no(up), e(10, 11), no(e(11, 32))), all_(e(11, 20), e(12, 11), no(e(10, 21)), no(e(11, 30)))), m, one(21))
    left_high = if_(either(all_(up, no(down), e(20, 21), no(e(21, 2))), all_(e(10, 21), e(22, 21), no(e(20, 11)), no(e(21, 0)))), m, one(11))
    out = []
    n = np.arange(2 * w) // 2 + np.arange(2 * w) % 2 * w
    k = np.arange(2 * h) // 2 + np.arange(2 * h) % 2 * h
    for i in range(3):
        top, bottom = (g.pick(g.beside(q[i], r[i]), 3, n) for q, r in ((left_high, right[0]), (left_low, right[1])))
        out.append(g.pick(g.stack(top, bottom), 2, k))
    return out


def lagfun_table(decay):
    """vf_lagfun.c keeps for each pixel the float32 v = max(p, v * decay) and answers it rounded. v is a byte x that was multiplied
    by decay m times, or so small that it is rounded to 0 and every byte from 1 on takes its place: (m and x -> v rounded;
    m and x -> the least byte that takes its place in the next frame), for m from 0 to the last whose values are not all of that kind."""
    d = np.float32(decay)
    rows = [np.arange(256, dtype=np.float32)]
    while d != 1 and rows[-1][255] * d > np.float32(.5) and len(rows) <= 4096:
        rows.append(rows[-1] * d)
    made = np.array(rows)
    after = made * d
    return np.rint(made).astype(np.int32), np.where(after > np.float32(.5), np.ceil(after), 0).astype(np.int32)


def _lagfun(g, planes, a):
    """A plane, then for each of its pixels: the byte that v was made of, and how many frames ago, as a low byte and if need be
    a high one. Those three are answered again, for the next frame, behind the result."""
    p, x, *age = planes
    made, least = lagfun_table(a["decay"])
    ages = len(made)
    if len(age) != (ages > 1) + (ages > 256):
        raise ValueError(f"lagfun: {len(age)} planes of ages for {ages} ages")
    if ages == 1:  # decay 1: the greatest so far. decay near 0: the pixel itself
        kept = g.where("Greater", p, g.add(g.table(least[0], x), -1), p, x)
        return [kept, kept]
    m = age[0] if len(age) == 1 else g.add(age[0], g.mul(age[1], 256))
    m = g.clamp(m, 0, ages - 1)
    threshold = g.add(g.table(least.ravel(), g.add(g.mul(m, 256), x)), -1)
    x = g.where("Greater", p, threshold, p, x)
    m = g.where("Greater", p, threshold, 0, g.clamp(g.add(m, 1), 0, ages - 1))
    out = g.table(made.ravel(), g.add(g.mul(m, 256), x))
    if len(age) == 1:
        return [out, x, m]
    high = g.shr(m, 8)
    return [out, x, g.clamp(g.sub(m, g.mul(high, 256))), high]


def _tmidequalizer(g, planes, a):
    """vf_tmidequalizer.c: the frames around the one in the middle, in the order of time. For each value the table has the mean
    of it and of the values that the other frames have as often below them, those of the frames before weighted by `kernel` from
    the farthest on and those behind from the nearest on, in float32. The C's histograms are counts / 256 in float, which are
    exact, so it compares them as the counts compare."""
    r = len(planes) // 2
    cur = planes[r]
    sums = [g.cumsum(g.counts(p, 256), 3) for p in planes]
    for s in sums:
        s.lo, s.hi = 0, cur.h * cur.w
    values = g.cols(np.arange(256), 1)
    total, weight = g.real(values), np.float32(1)
    for j, other in enumerate(sums[:r] + sums[r + 1:]):
        at = g.cols(np.zeros(256, int), 1)  # how many values of `other` have fewer pixels up to them: up to 255
        for step in (128, 64, 32, 16, 8, 4, 2, 1):
            at = g.where("Greater", sums[r], g.taken(other, g.add(at, step - 1)), g.add(at, step), at)
        k = np.float32(a["kernel"][j % r])
        weight = weight + k
        total = total + g.real(at) * k
    table = (total / weight).lrint()
    table.lo, table.hi = max(table.lo, 0), min(table.hi, 255)
    return [g.taken(table, cur)]


def _framerate(g, planes, a):
    """vf_framerate.c: this plane of two frames, mixed by factor / 128 with halves up, as the x86 code does. With the scene
    score: also the luma of the two, and of the two that the score was last taken of. Where the score is `scene` or more, the
    nearer of the two is taken. The score is the mean difference of the two, in percent, or how far it is from that mean of
    the two before, if that is less; in double, rounded to float."""
    x, y = planes[:2]
    mixed = g.shr(g.sum([(x, 128 - a["factor"]), (y, a["factor"])], 64), 7)
    if len(planes) == 2:
        return [mixed]
    h, w = planes[2].size

    def mafd(u, v):
        sad = g.pick(g.pick(g.cumsum(g.cumsum(_distance(g, u, v), 3), 2), 2, [h - 1]), 3, [w - 1])
        return g.real(sad, np.float64) * np.float64(100) / np.float64(w * h) / np.float64(256)

    now, before = mafd(*planes[2:4]), mafd(*planes[4:6])
    score = now.min((now - before).max(before - now)).to(np.float32).to(np.float64)
    score = g.pick(g.pick(score, 2, [0] * x.h), 3, [0] * x.w)
    return [g.above(np.float64(a["scene"]), score, mixed, y if a["factor"] > 64 else x)]


def _minterpolate(g, planes, a):
    """vf_minterpolate.c, mi_mode=blend: this plane of two frames, mixed by alpha / 1024. With the detection of changes of
    scene: also the luma of the frame before them and of the two. The score is the mean difference of the two, in percent, or
    how far it is from that mean of the two before, if that is less; in double, rounded to float. Where it is the threshold or
    more, the nearer of the two frames is taken."""
    x, y = planes[:2]
    mixed = g.shr(g.sum([(x, 1024 - a["alpha"]), (y, a["alpha"])], 512), 10)
    if len(planes) == 2:
        return [mixed]
    h, w = planes[2].size

    def mafd(u, v):
        sad = g.pick(g.pick(g.cumsum(g.cumsum(_distance(g, u, v), 3), 2), 2, [h - 1]), 3, [w - 1])
        return g.real(sad, np.float64) * np.float64(100) / np.float64(w * h) / np.float64(256)

    before, now = mafd(*planes[2:4]), mafd(*planes[3:5])
    score = now.min((now - before).max(before - now)).to(np.float32).to(np.float64)
    score = g.pick(g.pick(score, 2, [0] * x.h), 3, [0] * x.w)
    return [g.above(np.float64(a["threshold"]), score, mixed, y if a["alpha"] > 512 else x)]


def _fieldmatch(g, planes, a):
    """vf_fieldmatch.c, combmatch=none: the planes of the frame before, this one and the next. The field `field` is this
    frame's; the other one is kept or taken from the frame before (other: from the next), whichever fits worse does not get it.
    What decides are sums over the pixels that differ between the two, with its thresholds, in float."""
    prev, cur, after = planes[:3], planes[3:6], planes[6:]
    field, other = a["field"], after if a["other"] else prev
    base = 2 - field
    totals = [None] * 6  # pc, pm, pml, nc, nm, nml

    def bit(x, over):
        return g.where("Greater", x, over, g.flat(x.h, x.w, 1), 0)

    def shifted(v, k):
        """The columns that are k further right, the edge ones again where there are none (they are not looked at)."""
        return g.pick(v, 3, [min(max(x + k, 0), v.w - 1) for x in range(v.w)])

    def inside(v, k):
        """A mask that is 1 where the column k further right is one."""
        return g.mul(v, g.cols(np.array([int(0 <= x + k < v.w) for x in range(v.w)]), v.h))

    for p in range(a["planes"]):
        h, w = cur[p].size
        ys = range(2, h - 2, 2)
        n = len(ys)
        if not n:
            continue
        hsub = a["shifts"][2 * p]
        start = base if field != 1 else base + 2  # the field rows of the differences that the map is made of
        rows = [start - 2 + 2 * i for i in range(h // 2)]
        d = _distance(g, g.pick(cur[p], 2, rows), g.pick(other[p], 2, rows))
        # The rows of its differences are that far apart, which for the chroma is half a row of the luma: where a plane is
        # wider, the end of a row is what the next one wrote there, its own start
        apart_by = (a["width"] >> int(p > 0)) + 15 & -16
        if w > apart_by:
            below = g.pick(g.pick(d, 2, [min(i + 1, len(rows) - 1) for i in range(len(rows))]), 3, range(w - apart_by))
            last = g.rows(np.array([int(i == len(rows) - 1) for i in range(len(rows))]), w - apart_by)
            d = g.beside(g.pick(d, 3, range(apart_by)), g.where("Greater", last, 0, g.pick(d, 3, range(apart_by, w)), below))
        # row i of the map looks at the rows i + 1 of d, one above and below, and two
        at = lambda k: g.pick(d, 2, [min(max(i + 1 + k, 0), len(rows) - 1) for i in range(n)])
        near = [at(-1), at(0), at(1)]
        mid = near[1]
        three, strong = [bit(v, 3) for v in near], [bit(v, 19) for v in near]

        def around(masks):
            col = g.add(g.add(masks[0], masks[1]), masks[2])
            return g.sum([(col, 1), (shifted(col, -1), 1), (shifted(col, 1), 1)])

        first = g.mul(bit(mid, 3), bit(around(three), 1))
        count = around(strong)
        wide = []
        for k, mask in ((-2, g.rows(np.array([int(i != 0) for i in range(n)]), w)), (-1, None), (1, None),
                        (2, g.rows(np.array([int(y != h - 4) for y in ys]), w))):
            b = bit(at(k), 19)
            if mask is not None:
                b = g.mul(b, mask)
            seen = b
            for dx in (-4, -3, -2, -1, 1, 2, 3, 4):
                seen = g.max(seen, inside(shifted(b, dx), dx))
            wide.append(seen)
        upper2, upper, lower, lower2 = wide
        both = g.max(g.mul(upper, g.max(lower, upper2)), g.mul(lower, g.max(upper, lower2)))
        # upper and lower of the 3x3 alone: where both are, the second bit is set at once
        u3, l3 = (g.max(strong[i], g.max(shifted(strong[i], -1), shifted(strong[i], 1))) for i in (0, 2))
        strongest = g.mul(g.mul(first, bit(mid, 19)), bit(count, 3))
        second = g.mul(strongest, g.max(g.mul(u3, l3), both))
        third = g.mul(g.mul(strongest, g.sub(g.flat(n, w, 1), g.max(g.mul(u3, l3), both))), bit(count, 5))
        columns = np.array([int(1 <= x < w - 1) for x in range(w)])
        maps = [g.mul(m, g.cols(columns, n)) for m in (first, second, third)]
        # row j of the accumulation has the rows j and j + 1 of the map, whose row 0 is at `base` if the field is 0
        zero = g.flat(1, w, 0)
        ends = lambda m: g.stack(zero, m) if field == 1 else g.stack(m, zero)
        any_of = [g.max(g.pick(v, 2, range(n)), g.pick(v, 2, range(1, n + 1))) for v in (ends(m) for m in maps)]
        startx = 8 >> hsub if p else 8
        y0, y1 = (v >> a["shifts"][2 * p + 1] if p else v for v in (a["y0"], a["y1"]))
        area = np.outer([int(y0 == y1 or y < y0 or y > y1) for y in ys], [int(startx <= x < w - startx) for x in range(w)])
        any_of = [g.mul(m, g.where("Greater", g.rows(area.any(1).astype(int), w), 0,
                                   g.cols(area.any(0).astype(int), n), 0)) for m in any_of]

        def row(src, first_row):
            return g.pick(src, 2, [first_row + 2 * j for j in range(n)])

        here = g.sum([(row(cur[p], base - 1), 1), (row(cur[p], base + 1), 4), (row(cur[p], base + 3), 1)])
        for side, src in ((0, cur[p]), (3, other[p])):
            far = _distance(g, g.mul(g.add(row(src, base), row(src, base + 2)), 3), here)
            for k, (m, over) in enumerate(zip(any_of, (23, 42, 42))):
                term = g.mul(g.where("Greater", far, over, far, 0), m)
                per_row = g.pick(g.cumsum(term, 3), 3, [w - 1])
                total = g.long(g.pick(g.cumsum(per_row, 2), 2, [n - 1]))
                totals[side + k] = total if totals[side + k] is None else g.add(totals[side + k], total)
    pc, pm, pml, nc, nm, nml = totals if totals[0] is not None else [g.long(g.flat(1, 1, 0))] * 6

    # flags are images of one pixel that are 0 or 1: a product is "and", the greater of two is "or"
    def over(x, y):
        return g.where("Greater", x, y, 1, 0)

    def atleast(x, v):
        return over(x, v - 1)

    def under(x, v):
        return g.where("Greater", x, v - 1, 0, 1)

    weak = g.mul(g.mul(under(pm, 500), under(nm, 500)), g.mul(g.max(atleast(pml, 500), atleast(nml, 500)),
                                                              over(g.max(pml, nml), g.mul(g.min(pml, nml), 3))))
    pm, nm = g.where("Greater", weak, 0, pml, pm), g.where("Greater", weak, 0, nml, nm)
    norm1, norm2, mtn1, mtn2 = (g.long((g.real(v) / np.float32(6) + np.float32(0.5)).int()) for v in (pc, nc, pm, nm))
    most, norms = g.max(mtn1, mtn2), g.max(norm1, norm2)

    def ratio(x, y):
        return g.real(x) / g.real(g.max(y, g.long(g.flat(1, 1, 1))))

    c2, mr, c1 = ratio(most, g.min(mtn1, mtn2)), ratio(most, norms), ratio(norms, g.min(norm1, norm2))

    def apart(k, j):
        return g.max(over(g.mul(mtn2, j), g.mul(mtn1, k)), over(g.mul(mtn1, j), g.mul(mtn2, k)))

    def either(v):
        return g.max(atleast(mtn1, v), atleast(mtn2, v))

    moved = g.mul(either(500), apart(2, 1))
    for v, k, j in ((1000, 3, 2), (2000, 5, 4)):
        moved = g.max(moved, g.mul(either(v), apart(k, j)))
    moved = g.max(moved, g.mul(either(4000), g.above(c2, c1, 1, 0)))
    small = g.above(mr.to(np.float64), np.float64(0.005), 1, 0)
    moved = g.max(moved, g.mul(g.mul(small, atleast(most, 151)), apart(2, 1)))
    weave = g.where("Greater", moved, 0, over(mtn1, mtn2), over(norm1, norm2))
    out = []
    for p, v in enumerate(cur):
        # the woven frame: the rows of the parity `field` from the other frame, the others from this one
        mine = g.rows(np.array([int(y % 2 == field) for y in range(v.h)]), v.w)
        spread = g.pick(g.pick(weave, 2, [0] * v.h), 3, [0] * v.w)
        out.append(g.clamp(g.where("Greater", g.mul(spread, mine), 0, other[p], v)))
    return out


def _cells(g, v, n, axis, skip):
    """The sums along this axis of every skip-th pixel of each of the n-th parts of it, from the first of the part on."""
    size = v.size[axis - 2]
    ends = [size * k // n for k in range(n + 1)]
    mask = np.zeros(size, int)
    for a, b in zip(ends, ends[1:]):
        mask[a:b:skip] = 1
    if skip > 1:
        v = g.mul(v, g.cols(mask, v.h) if axis == 3 else g.rows(mask, v.w))
    sums = g.cumsum(v, axis)

    def upto(places):
        got = g.pick(sums, axis, [max(x - 1, 0) for x in places])
        if all(places):
            return got
        some = [int(x > 0) for x in places]
        return g.mul(got, g.cols(some, got.h) if axis == 3 else g.rows(some, got.w))
    return g.sub(upto(ends[1:]), upto(ends[:-1])), [len(range(a, b, skip)) for a, b in zip(ends, ends[1:])]


def _grid(g, v, skip):
    """vf_photosensitivity.c: of each cell of 8x8 the mean of the pixels that it looks at, rounded down; 0 if there is none."""
    sums, across = _cells(g, v, 8, 3, skip)
    sums, down = _cells(g, sums, 8, 2, skip)
    area = g.plane(np.maximum(np.outer(down, across), 1))
    return g.over(g.clamp(sums, 0, sums.hi), area, 255)


def _whole(g, v):
    """The sum of an image, as one pixel."""
    return g.pick(g.pick(g.cumsum(g.cumsum(v, 3), 2), 2, [v.h - 1]), 3, [v.w - 1])


def _photosensitivity(g, planes, a):
    """Three planes; the three that the last run made; how much the frame changed from the one before in each of the last
    frames - 1 runs, the oldest first, as a low and a high byte; and whether there was a run. Those are answered again, behind
    the result, which is also the last frame of the next run. The change is the sum of the differences of the cells of _grid. If
    it and the changes before, weighted by their age, reach the threshold, the frame is blended into the last one only as far
    as stays below it."""
    new, last, (low, high, seen) = planes[:3], planes[3:6], planes[6:]
    n, skip = a["frames"], a["skip"]
    grids = [_grid(g, v, skip) for v in new]
    old = [_grid(g, v, skip) for v in last]

    def change(these):
        total = None
        for x, y in zip(these, old):
            d = g.sub(x, y)
            d = _whole(g, g.max(d, g.mul(d, -1)))
            total = d if total is None else g.add(total, d)
        return total

    this = change(grids)
    ages = g.cols(np.arange(1, n), 1)
    parts = []
    for byte in (low, high):
        s = g.pick(g.cumsum(g.mul(byte, ages), 3), 3, [n - 2])
        s.lo, s.hi = 0, min(s.hi, (191 if byte is high else 255) * n * (n - 1) // 2)
        parts.append(s)
    current = g.div(g.add(g.mul(parts[1], 256), parts[0]), n)
    threshold = a["threshold"]
    made, kept = new, this
    if not a["bypass"]:
        taken = g.where("Greater", g.add(current, this), threshold - 1, g.where("Greater", seen, 0, 0, 1), 1)
        # (threshold - current) / this, of floats, times 256 and cut off; nothing if that is not above 0
        over = g.add(g.mul(current, -1), threshold)
        part = (g.real(over) / g.real(this).max(np.float32(1))).max(np.float32(0)).min(np.float32(1)) * np.float32(256)
        mix = part.int()
        mix.lo, mix.hi = 0, 256
        mix = g.where("Greater", taken, 0, 256, mix)
        h, w = new[0].size
        by = g.pick(g.pick(mix, 2, [0] * h), 3, [0] * w)
        made = [g.shr(g.add(g.mul(y, g.add(g.mul(by, -1), 256)), g.mul(x, by)), 8) for x, y in zip(new, last)]
        made = [g.clamp(v) for v in made]
        kept = g.where("Greater", taken, 0, this, change([_grid(g, v, skip) for v in made]))
    kept = g.clamp(kept, 0, 48960)
    bytes_ = [g.clamp(v) for v in (g.sub(kept, g.mul(g.shr(kept, 8), 256)), g.shr(kept, 8))]
    shifted = [g.beside(g.pick(old_, 3, range(1, n - 1)), new_) if n > 2 else new_ for old_, new_ in zip((low, high), bytes_)]
    return [*made, *made, *shifted, g.flat(1, 1, 1)]


def _signalstats(g, planes, a):
    """Y, U and V, of which the chroma is smaller by the two shifts. vf_signalstats.c marks in the colour `colour` the pixels
    that the check `check` finds, and the chroma pixel of each. brng: a luma or chroma value beyond the range of studio video.
    tout: inside the frame, a pixel and its two neighbours of the line that stand out from the lines above and below, one away,
    and two away too if there are two. vrep: a line, from the fifth on, whose mean difference from the line four above is
    below 1."""
    luma, u, v = planes
    sw, sh = a["shift"]
    h, w = luma.size
    yes, no = g.flat(h, w, 1), g.flat(h, w, 0)

    def above(x, k):
        return g.where("Greater", x, k, 1, 0)

    def below(x, k):
        return g.where("Greater", x, k - 1, 0, 1)
    if a["check"] == 2:
        back = [c >> sw for c in range(w)], [r >> sh for r in range(h)]
        found = g.max(below(luma, 16), above(luma, 235))
        for c in (u, v):
            full = g.pick(g.pick(c, 2, back[1]), 3, back[0])
            found = g.max(found, g.max(below(full, 16), above(full, 240)))
    elif a["check"] == 0:
        found = no
        if h >= 3 and w >= 3:
            def outlier(j):
                up = g.pick(luma, 2, [max(r - j, 0) for r in range(h)])
                down = g.pick(luma, 2, [min(r + j, h - 1) for r in range(h)])
                d = [g.sub(x, y) for x, y in ((up, luma), (down, luma), (down, up))]
                d = [g.max(x, g.mul(x, -1)) for x in d]
                one = above(g.sub(g.shr(g.add(d[0], d[1]), 1), d[2]), 4)
                three = one
                for dx in (-1, 1):
                    three = g.mul(three, g.pick(one, 3, [min(max(c + dx, 0), w - 1) for c in range(w)]))
                return three
            near = g.rows([int(1 <= r < h - 1) for r in range(h)], w)
            two = g.rows([int(2 <= r < h - 2) for r in range(h)], w)
            found = g.where("Greater", two, 0, g.mul(outlier(1), outlier(2)), outlier(1))
            found = g.mul(g.mul(found, near), g.cols([int(1 <= c < w - 1) for c in range(w)], h))
    else:
        found = no
        if h > 4:
            d = g.sub(g.pick(luma, 2, [max(r - 4, 0) for r in range(h)]), luma)
            total = g.pick(g.cumsum(g.max(d, g.mul(d, -1)), 3), 3, [w - 1])
            line = g.mul(below(total, w), g.rows([int(r >= 4) for r in range(h)], 1))
            found = g.pick(line, 3, [0] * w)
    found = g.clamp(found, 0, 1)
    colour = a["colour"]
    out = [g.where("Greater", found, 0, colour[0], luma)]
    ch, cw = u.size
    least = found
    if sh:
        rows = [g.pick(least, 2, [min((r << sh) + k, h - 1) for r in range(ch)]) for k in range(1 << sh)]
        least = g.max(rows[0], rows[1])
    if sw:
        cols = [g.pick(least, 3, [min((c << sw) + k, w - 1) for c in range(cw)]) for k in range(1 << sw)]
        least = g.max(cols[0], cols[1])
    return [*out, *(g.where("Greater", least, 0, colour[p], x) for p, x in ((1, u), (2, v)))]


def _remap(g, planes, a):
    """The planes of the source, then the x and the y map, of the result's size with two bytes a pixel, the low one first.
    vf_remap.c: each pixel is the source's at (x, y) of the maps, or `fill`'s where that is outside of it."""
    *source, xs, ys = planes
    x, y = (g.add(g.mul(g.pick(m, 3, range(1, m.w, 2)), 256), g.pick(m, 3, range(0, m.w, 2))) for m in (xs, ys))
    h, w = source[0].size
    index = g.add(g.mul(g.clamp(y, 0, h - 1), w), g.clamp(x, 0, w - 1))
    out = []
    for p, value in zip(source, a["fill"]):
        got = g.taken(p, index)
        out.append(g.where("Greater", x, w - 1, value, g.where("Greater", y, h - 1, value, got)))
    return out


def _backgroundkey(g, planes, a):
    """Y, U and V (or G, B and R), of which the last two are smaller by the two shifts; the three of the background, and whether
    there is one. vf_backgroundkey.c: the alpha of a pixel is by how much it and its chroma differ from the background's: all or
    nothing around `least`, or with a blend what (least - difference) / blend leaves of 255, in float32. Where the sum of the
    differences is above `limit`, this frame is the background of the next one. Answered: the alpha, then the states."""
    new, old, seen = planes[:3], planes[3:6], planes[6]
    sw, sh = a["shift"]
    h, w = new[0].size
    have = _spread(g, seen, (h, w))
    background = [g.where("Greater", g.pick(g.pick(have, 2, range(v.h)), 3, range(v.w)), 0, b, v) for v, b in zip(new, old)]
    difference = None
    for p, (v, b) in enumerate(zip(new, background)):
        d = g.sub(v, b)
        d = g.max(d, g.mul(d, -1))
        if p:
            d = g.pick(g.pick(d, 2, [r >> sh for r in range(h)]), 3, [c >> sw for c in range(w)])
        difference = d if difference is None else g.add(difference, d)
    difference = g.clamp(difference, 0, 3 * 255)
    least, blend = a["least"], np.float32(a["blend"])
    if blend > 0:
        part = (g.real(g.add(g.mul(difference, -1), least)) / float(blend)).max(np.float32(0)).min(np.float32(255))
        alpha = (part * np.float32(-1) + np.float32(255)).int()
    else:
        alpha = g.where("Greater", difference, least, 255, 0)
    total = g.pick(g.pick(g.cumsum(g.cumsum(difference, 3), 2), 2, [h - 1]), 3, [w - 1])
    changed = g.above(g.real(total), np.float32(a["limit"]), g.flat(1, 1, 1), g.flat(1, 1, 0))
    kept = [g.where("Greater", _spread(g, changed, v.size), 0, v, b) for v, b in zip(new, background)]
    return [g.clamp(alpha), *kept, g.flat(1, 1, 1)]


def _spread(g, v, size):
    """An image of one pixel as one of this size."""
    return g.pick(g.pick(v, 2, [0] * size[0]), 3, [0] * size[1])


_ROWS = ("made", "second")
WRITTEN = {
    "mean": ((), _mean),
    "pick": (("rows", "cols"), _pick),
    "yadif": ((*_ROWS, "spatial"), _yadif),
    "bwdif": ((*_ROWS, "intra"), _bwdif),
    "w3fdif": (("made", "complex"), _w3fdif),
    "kerndeint": (("made", "threshold", "two_way", "all", "alone", "range", "color"), _kerndeint),
    "deflicker": (("mode",), _deflicker),
    "fade": (("first", "done", "step", "base", "per", "over", "turn", "colour", "half"), _fade),
    "amplify": (("factor", "threshold", "tolerance", "low", "high"), _amplify),
    "tmidequalizer": (("kernel",), _tmidequalizer),
    "framerate": (("factor", "scene"), _framerate),
    "minterpolate": (("alpha", "threshold"), _minterpolate),
    "fieldmatch": (("field", "other", "y0", "y1", "planes", "shifts", "width"), _fieldmatch),
    "atadenoise": (("thresholds", "serial"), _atadenoise),
    "dotcrawl": (("spatial", "temporal"), _dotcrawl),
    "rainbows": (("temporal", "least"), _rainbows),
    "lowpass": (("first", "complex"), _lowpass),
    "lagfun": (("decay",), _lagfun),
    "photosensitivity": (("frames", "threshold", "skip", "bypass"), _photosensitivity),
    "signalstats": (("check", "shift", "colour"), _signalstats),
    "remap": (("fill",), _remap),
    "backgroundkey": (("shift", "least", "blend", "limit"), _backgroundkey),
    "super2xsai": ((), _super2xsai),
}
