"""ffmpeg's deblock, bilateral and dblur as ONNX operators: what the operators of scripts/vision_filters.py are for the others. Python
after ffmpeg 6.1.1's C, with the same operations in the same order: tested, not proved."""
import ctypes
import ctypes.util
import math

import numpy as np

f32 = np.float32
_libm = ctypes.CDLL(ctypes.util.find_library("m") or "libm.so.6")


def _m(name, x):
    """libm's float function, as the C code calls it."""
    f = getattr(_libm, name)
    f.restype, f.argtypes = ctypes.c_float, [ctypes.c_float]
    return f32(f(float(x)))


def _edges(size, block, last):
    """The edges at block, 2 block, ... below `last`."""
    return list(range(block, last, block))


def _deblock_edges(g, v, axis, edges, a):
    """The pixels on both sides of each edge, which cross `axis` (the edges between columns: 3, between rows: 2): what each
    becomes where the steps beside its edge are all small, and where they are not (1) . No two edges reach the same pixel."""
    weak, (ath, bth, gth, dth) = a["weak"], a["thresholds"]
    reach = (-2, -1, 0, 1) if weak else (-3, -2, -1, 0, 1, 2)
    size = v.size[axis - 2]
    cls, edge = [0] * size, [edges[0]] * size  # cls: which pixel of an edge it is, 0 for none
    for e in edges:
        for k, off in enumerate(reach):
            cls[e + off], edge[e + off] = k + 1, e
    at = {off: g.pick(v, axis, [min(max(e + off, 0), size - 1) for e in edge]) for off in reach}
    delta = g.sub(at[0], at[-1])
    tests = [(delta, ath), (g.sub(at[-1], at[-2]), bth)]
    tests += [(g.sub(at[0], at[1]), gth)] if weak else [(g.sub(at[1], at[2]), gth), (g.sub(at[0], at[1]), dth)]
    bad = None
    for d, t in tests:  # |d| >= t
        over = g.where("Greater", g.max(d, g.mul(d, -1)), t - 1, 1, 0)
        bad = over if bad is None else g.max(bad, over)
    # what each pixel of an edge gets of the step across it, divided towards 0 as C does
    parts = (8, 2, -2, -8) if weak else (8, 4, 2, -2, -4, -8)
    d = np.arange(-255, 256)
    table = np.concatenate([np.zeros(511, np.int64)] + [np.sign(d) * (np.abs(d) // abs(p)) * (1 if p > 0 else -1) for p in parts])
    base = [c * 511 + 255 for c in cls]
    base = g.cols(base, v.h) if axis == 3 else g.rows(base, v.w)
    return g.clamp(g.add(v, g.table([int(x) for x in table], g.add(delta, base)))), bad


def _deblock_rows(g, v, edges, a):
    """The edges between rows: each pixel along one for itself."""
    made, bad = _deblock_edges(g, v, 2, edges, a)
    return g.where("Greater", bad, 0, v, made)


def _deblock_columns(g, v, edges, a):
    """The edges between columns, `block` rows at a time. The C code steps its pointer at the end of its loop and leaves the loop's
    body with `continue`, so after the first row that fails the test it looks at that row again and again: of each block of rows,
    those above the first that fails are filtered. Answered are the filtered pixels and, for each, whether its row still was."""
    block = a["block"]
    made, bad = _deblock_edges(g, v, 3, edges, a)
    starts = [y - y % block for y in range(v.h)]
    before = g.pick(g.cumsum(bad, 2, before=True), 2, starts)
    ok = g.where("Greater", g.sub(g.cumsum(bad, 2), before), 0, 0, 1)
    return g.where("Greater", ok, 0, made, v), ok, made, bad


def _deblock(g, planes, a):
    """vf_deblock.c goes through blocks of `block` pixels: the edges between columns in the rows of the first blocks, then for
    each further row of blocks but the last short one the edge above it and the edges between its columns, then those alone for
    what is left.

    A row of blocks depends on the one above it: the row edge between them reads the two or three rows above it, which the column
    edges there have changed or, after a row of pixels that failed their test, have not. That is all that is passed on, one
    number of 0 to 3 for each column edge: how many of those rows were changed. So the function from the number above to the
    number below is made of every row of blocks at once, for each of the 3 or 4 numbers, and the functions are composed in
    pairs, pairs of pairs and so on. With block >= 6 (weak: 4) nothing else reaches from one edge to another."""
    v, block, weak = planes[0], a["block"], a["weak"]
    across = _edges(v.w, block, v.w)
    down = _edges(v.h, block, v.h - block)
    if not across:
        return [_deblock_rows(g, v, down, a) if down else v]
    if not down:
        return [_deblock_columns(g, v, across, a)[0]]
    reach, count = 2 if weak else 3, len(down)
    below, place, of = [0] * v.h, [9] * v.h, [0] * v.h  # place: which of the rows above an edge, 9 for none
    for k, e in enumerate(down):
        for r in range(reach):
            below[e + r], place[e - reach + r], of[e - reach + r] = 1, r, k
    below, place = g.rows(below, v.w), g.rows(place, v.w)
    raw = _deblock_edges(g, v, 3, across, a)
    raw = g.where("Greater", raw[1], 0, v, raw[0])  # as if every row of the block had passed until then

    def given(changed):
        """The plane with the row edges made, where of the rows above each `changed` were filtered: an image, or a number."""
        above = g.where("Greater", place, changed - 1, v, raw) if isinstance(changed, int) else g.where("Greater", changed, place, raw, v)
        return _deblock_rows(g, above, down, a)

    after = []
    for changed in range(reach + 1):
        data = g.where("Greater", below, 0, given(changed), v)
        ok = _deblock_columns(g, data, across, a)[1]
        total = None
        for r in range(reach):
            row = g.pick(ok, 2, [e - reach + r for e in down])
            total = row if total is None else g.add(total, row)
        after.append(total)
    step = 1
    while step < count:  # the function of a row of blocks, then of 2, 4, ...; the first one's is a constant
        inner = [g.pick(f, 2, [max(k - step, 0) for k in range(count)]) for f in after]
        composed = []
        for i in inner:
            out = after[reach]
            for t in range(reach - 1, -1, -1):
                out = g.where("Equal", i, t, after[t], out)
            composed.append(out)
        after, step = composed, step * 2
    made = given(g.pick(after[0], 2, of))
    data = g.where("Greater", below, 0, made, v)
    columns = _deblock_columns(g, data, across, a)[0]
    return [g.where("Greater", place, reach, columns, made)]


def _bilateral(g, planes, a):
    """vf_bilateral.c: a recursive filter along the rows, forwards and backwards, then down and up the columns, of the pixels
    (temp) and of their weights (factor). How much of the place before is kept goes with how close the two pixels of the source
    are: alpha e^(-difference / (255 sigmaR)), alpha = e^(-sqrt(2) / sigmaS), looked up by the difference."""
    v = planes[0]
    sigma_s, sigma_r = f32(a["sigmaS"]), f32(a["sigmaR"])
    inv_range = f32(1.0) / (sigma_r * f32(255))
    with np.errstate(divide="ignore"):
        alpha = _m("expf", -_m("sqrtf", 2) / sigma_s)
    keep = f32(1.0) - alpha
    table = [alpha * _m("expf", f32(-i) * inv_range) for i in range(256)] + [f32(0)]  # [256]: there is no place before
    col, row = g.cols(list(range(v.w)), v.h), g.rows(list(range(v.h)), v.w)

    def along(at, place, size, step):
        """For each pixel, the weight of the one before it (step -1) or behind it (1) along `at`, 0 where there is none."""
        other = g.pick(v, at, [min(max(i + step, 0), size - 1) for i in range(size)])
        d = g.sub(v, other)
        edge = 0 if step < 0 else size - 1
        return g.real_table(table, g.where("Equal", place, edge, 256, g.clamp(g.max(d, g.mul(d, -1)), 0, 255)))

    def ends(place, edge, first, other):
        return g.real_where("Equal", place, edge, first, other)

    x = g.real(v)
    one = x * 0.0 + 1.0
    rest = one * keep
    before, behind = along(3, col, v.w, -1), along(3, col, v.w, 1)
    temp = g.lrec(ends(col, 0, x, x * keep), before, 3) + g.lrec(ends(col, v.w - 1, x, x * keep), behind, 3, back=True)
    # the last pixel's weight gets the 1 that the way back starts with
    factor = g.lrec(ends(col, 0, one, rest), before, 3) + g.lrec(ends(col, v.w - 1, one, rest), behind, 3, back=True)
    above, below = along(2, row, v.h, -1), along(2, row, v.h, 1)
    low = v.h - 1
    got = g.lrec(ends(row, 0, temp, temp * keep), above, 2)
    weights = g.lrec(ends(row, 0, factor, factor * keep), above, 2)
    got = got + g.lrec(ends(row, low, temp, temp * keep), below, 2, back=True)
    weights = weights + g.lrec(ends(row, low, factor, factor * keep), below, 2, back=True)
    return [(got / weights).nearest()]


def _dblur_numbers(angle, radius):
    """set_params of vf_dblur.c."""
    angle = f32(float(f32(angle)) * math.pi / float(f32(180)))
    radius = f32(radius)
    mu, nu = _m("cosf", angle), _m("sinf", angle)
    r1, r2, r3 = (mu * radius) * (mu * radius), (nu * radius) * (nu * radius), mu * nu * radius * radius
    w1, w2 = _m("sqrtf", f32(.25) + r1), _m("sqrtf", f32(.25) + r2)
    a0 = (w1 + f32(.5)) * (w2 + f32(.5)) - abs(r3)
    a1, a2, a3 = f32(.5) + w2 - a0, f32(.5) + w1 - a0, a0 - w1 - w2
    return f32(1.0) / a0, -a2 / a0, -a1 / a0, -a3 / a0, bool(r3 > 0)


def _dblur(g, planes, a):
    """vf_dblur.c: the rows from the second one down, each along x from the row above it, then those but the last up, along x
    the other way from the row below; which way is first goes with the sign of R3."""
    v = planes[0]
    b0, b1, q, c, forward = _dblur_numbers(a["angle"], a["radius"])
    x = g.real(v)

    if v.h > 1:
        first = g.pick(x, 2, [0])
        down = g.dblur_rows(g.pick(x, 2, list(range(1, v.h))), first, b0, b1, q, c, not forward, False)
        x = down._made(g.op("Concat", first.name, down.name, axis=2), -1e30, 1e30)
        x.h = v.h
        last = g.pick(x, 2, [v.h - 1])
        up = g.dblur_rows(g.pick(x, 2, list(range(v.h - 1))), last, b0, b1, q, c, forward, True)
        x = up._made(g.op("Concat", up.name, last.name, axis=2), -1e30, 1e30)
        x.h = v.h
    return [x.nearest()]


WRITTEN = {
    "bilateral": (("sigmaS", "sigmaR"), _bilateral),
    "dblur": (("angle", "radius"), _dblur),
    "deblock": (("block", "weak", "thresholds"), _deblock),
}
