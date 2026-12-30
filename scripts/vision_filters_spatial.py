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


def _reach(weak):
    return (-2, -1, 0, 1) if weak else (-3, -2, -1, 0, 1, 2)


def _bad(g, at, a):
    """Of each pixel of an edge, from the pixels `at` the offsets about it: 1 where a step beside the edge is not small."""
    ath, bth, gth, dth = a["thresholds"]
    tests = [(g.sub(at[0], at[-1]), ath), (g.sub(at[-1], at[-2]), bth)]
    tests += [(g.sub(at[0], at[1]), gth)] if a["weak"] else [(g.sub(at[1], at[2]), gth), (g.sub(at[0], at[1]), dth)]
    bad = None
    for d, t in tests:  # |d| >= t
        over = g.where("Greater", g.max(d, g.mul(d, -1)), t - 1, 1, 0)
        bad = over if bad is None else g.max(bad, over)
    return bad


def _steps(weak):
    """What each pixel of an edge gets of the step across it, in eighths."""
    return (1, 4, -4, -1) if weak else (1, 2, 4, -4, -2, -1)


def _part(g, delta, eighths):
    """delta times `eighths` (an image or a number) / 8, divided towards 0 as C does."""
    signed = g.mul(delta, eighths) if isinstance(eighths, int) else g._new(delta, -255 * 4, 255 * 4, "Mul", g.int(delta), g.int(eighths))
    size = g.shr(g.max(signed, g.mul(signed, -1)), 3)
    return g.where("Greater", signed, 0, size, g.mul(size, -1))


def _columns(g, v, edges, a):
    """The pixels at each offset about the edges between columns, from left to right: images with a column for each edge."""
    return {off: g.pick(v, 3, [min(max(e + off, 0), v.w - 1) for e in edges]) for off in _reach(a["weak"])}


def _scatter(g, v, made, edges):
    """v with its columns about the edges from `made`, images as _columns answers. No two edges reach the same pixel."""
    index = list(range(v.w))
    for i, (off, _) in enumerate(made.items()):
        for k, e in enumerate(edges):
            if 0 <= e + off < v.w:
                index[e + off] = v.w + i * len(edges) + k
    return g.pick(g.beside(v, *made.values()), 3, index)


def _filtered(g, at, a):
    """An edge's pixels, `at` the offsets about it: what each becomes where the steps beside the edge are all small, and where
    they are not (1)."""
    delta = g.sub(at[0], at[-1])
    return {off: g.clamp(g.add(v, _part(g, delta, part))) for part, (off, v) in zip(_steps(a["weak"]), at.items())}, _bad(g, at, a)


def _columns(g, v, edges, a):
    """The pixels at each offset about the edges between columns, from left to right: images with a column for each edge."""
    return {off: g.pick(v, 3, [min(max(e + off, 0), v.w - 1) for e in edges]) for off in _reach(a["weak"])}


def _scatter(g, v, made, edges):
    """v with its columns about the edges from `made`, images as _columns answers. No two edges reach the same pixel."""
    index = list(range(v.w))
    for i, (off, _) in enumerate(made.items()):
        for k, e in enumerate(edges):
            if 0 <= e + off < v.w:
                index[e + off] = v.w + i * len(edges) + k
    return g.pick(g.beside(v, *made.values()), 3, index)


def _filtered(g, at, a):
    """An edge's pixels, `at` the offsets about it: what each becomes where the steps beside the edge are all small, and where
    they are not (1)."""
    delta = g.sub(at[0], at[-1])
    return {off: g.clamp(g.add(v, _part(g, delta, part))) for part, (off, v) in zip(_steps(a["weak"]), at.items())}, _bad(g, at, a)


def _row_edges(g, at, a):
    """Edges between rows, one in each row of the images `at` the offsets about them: what the pixels at each offset become."""
    made, bad = _filtered(g, at, a)
    return {off: g.where("Greater", bad, 0, v, made[off]) for off, v in at.items()}


def _passing(g, at, made, bad, a):
    """The C code steps its pointer at the end of its loop and leaves the loop's body with `continue`, so after the first row that
    fails the test it looks at that row again and again: of each block of rows, those above the first that fails are filtered."""
    block = a["block"]
    starts = [y - y % block for y in range(bad.h)]
    failed = g.sub(g.cumsum(bad, 2), g.pick(g.cumsum(bad, 2, before=True), 2, starts))
    return {off: g.where("Greater", failed, 0, v, made[off]) for off, v in at.items()}


def _stack(g, images):
    top = images[0]
    for image in images[1:]:
        top = g.stack(top, image)
    return top


def _deblock(g, planes, a):
    """vf_deblock.c goes through blocks of `block` pixels: the edges between columns in the rows of the first blocks, then for
    each further row of blocks but the last short one the edge above it and the edges between its columns, then those alone for
    what is left.

    A row of blocks depends on the one above it: the row edge between them reads the two or three rows above it, which the column
    edges there have changed or, after a row of pixels that failed their test, have not. That is all that is passed on, one
    number of 0 to 3 for each column edge: how many of those rows were changed. So the function from the number above to the
    number below is made of every row of blocks at once, for each of the 3 or 4 numbers, and the functions are composed in
    pairs, pairs of pairs and so on. With block >= 6 (weak: 4) nothing else reaches from one edge to another.

    The column edges see what a row edge wrote only in the two or three rows below it. So their filter runs over the whole plane
    once, and after that over images of those rows alone, one row for each row edge."""
    v, block, weak = planes[0], a["block"], a["weak"]
    across = _edges(v.w, block, v.w)
    down = _edges(v.h, block, v.h - block)
    offs = _reach(weak)
    reach, count = 2 if weak else 3, len(down)
    if not across:
        if not down:
            return [v]
        made = _row_edges(g, {off: g.pick(v, 2, [e + off for e in down]) for off in offs}, a)
        index = list(range(v.h))
        for i, off in enumerate(offs):
            for k, e in enumerate(down):
                index[e + off] = v.h + i * count + k
        return [g.pick(_stack(g, [v, *(made[off] for off in offs)]), 2, index)]
    at = _columns(g, v, across, a)
    filtered, bad = _filtered(g, at, a)
    if not down:
        return [_scatter(g, v, _passing(g, at, filtered, bad, a), across)]
    rows = {off: g.pick(v, 2, [e + off for e in down]) for off in offs}
    above = []  # the rows above the edges as they are if every row of their block passes
    for r in range(reach):
        lines = [e - reach + r for e in down]
        here = {off: g.pick(x, 2, lines) for off, x in at.items()}
        made = {off: g.where("Greater", g.pick(bad, 2, lines), 0, here[off], g.pick(x, 2, lines)) for off, x in filtered.items()}
        above.append(_scatter(g, g.pick(v, 2, lines), made, across))

    def given(changed):
        """The row edges, where of the rows above each `changed` were filtered: an image of one row for each edge, or a number."""
        near = dict(rows)
        for r, up in enumerate(above):
            off = r - reach
            if isinstance(changed, int):
                near[off] = up if changed > r else rows[off]
            else:
                near[off] = g.where("Greater", changed, r, up, rows[off])
        return _row_edges(g, near, a)

    # of the rows just above each edge, how many the block they are in passes if the rows its own row edge wrote all pass
    total = g.cumsum(bad, 2)
    head = g.pick(total, 2, [p + reach - 1 for p in [0, *down[:-1]]])
    tail = None
    for r in range(reach):
        passed = g.where("Greater", g.sub(g.pick(total, 2, [e - reach + r for e in down]), head), 0, 0, 1)
        tail = passed if tail is None else g.add(tail, passed)
    first = g.pick(bad, 2, [0])
    for r in range(1, reach):
        first = g.max(first, g.pick(bad, 2, [r]))
    after = []
    for changed in range(reach + 1):
        lower = given(changed)
        failed = _bad(g, _columns(g, _stack(g, [lower[r] for r in range(reach)]), across, a), a)
        worst = g.pick(failed, 2, list(range(count)))
        for r in range(1, reach):
            worst = g.max(worst, g.pick(failed, 2, list(range(r * count, (r + 1) * count))))
        worst = g.stack(first, g.pick(worst, 2, list(range(count - 1)))) if count > 1 else first
        after.append(g.where("Greater", worst, 0, 0, tail))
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
    edge = [min(range(len(across)), key=lambda k: abs(across[k] - x)) for x in range(v.w)]  # the edge a column may be at
    made = given(g.pick(after[0], 3, edge))
    lower = _stack(g, [made[r] for r in range(reach)])
    lower_at = _columns(g, lower, across, a)
    lower_filtered, lower_bad = _filtered(g, lower_at, a)
    index, last = list(range(v.h)), list(range(v.h))
    for r in range(reach):
        for k, e in enumerate(down):
            index[e + r] = v.h + r * count + k
            last[e - reach + r] = v.h + r * count + k

    def merged(top, below):
        return g.pick(g.stack(top, below), 2, index)

    at = {off: merged(x, lower_at[off]) for off, x in at.items()}
    filtered = {off: merged(x, lower_filtered[off]) for off, x in filtered.items()}
    columns = _scatter(g, merged(v, lower), _passing(g, at, filtered, merged(bad, lower_bad), a), across)
    return [g.pick(_stack(g, [columns, *(made[r - reach] for r in range(reach))]), 2, last)]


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
