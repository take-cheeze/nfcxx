"""The parts of ffmpeg's measuring filters that read pixels, as exact arithmetic on planes (scripts/vision_ints.py): operators of
the domain nfcxx.ffmpeg. They answer no picture but numbers: int32 as four bytes, the least first, one for each row (an image of
H x 4), column (4 x W) or block (four images of H x W side by side). scripts/vision_ffmpeg_measure.py makes what ffmpeg prints of
them, as libavfilter 6.1.1 does.
"""
from vision_filters import _distance, _join


def _bytes(g, v, axis=3):
    """An int32 image of no negative numbers -> its four bytes, beside one another (axis 3) or one below the other (2)."""
    parts = []
    for _ in range(4):
        high = g.shr(v, 8)
        parts.append(g.clamp(g.sub(v, g.mul(high, 256))))
        v = high
    return _join(g, axis, parts)


def _down(g, v):
    """The sum of each column, as one row."""
    return g.pick(g.cumsum(v, 2), 2, [v.h - 1])


def _along(g, v):
    """The sum of each row, as one column."""
    return g.pick(g.cumsum(v, 3), 3, [v.w - 1])


def _rowdiff(g, planes, a):
    """Of two planes, for each row: of "squares" of the differences, of "distances", or of pixels that are "equal"."""
    x, y = planes
    if a["kind"] == "squares":
        d = g.sub(x, y)
        d = g.mul(d, d)
    else:
        d = _distance(g, x, y)
        if a["kind"] == "equal":
            d = g.where("Greater", d, 0, 0, 1)
    return [_bytes(g, _along(g, d))]


def _blocks(g, planes, a):
    """vf_ssim.c: of each block of 4x4 of two planes, the sums of a, of b, of a*a + b*b and of a*b."""
    x, y = planes
    across, down = [4 * i for i in range(x.w // 4)], [4 * i for i in range(x.h // 4)]

    def cells(v):
        for axis, starts in ((3, across), (2, down)):
            total = None
            for k in range(4):
                got = g.pick(v, axis, [s + k for s in starts])
                total = got if total is None else g.add(total, got)
            v = total
        return v
    return [_bytes(g, cells(v)) for v in (x, y, g.add(g.mul(x, x), g.mul(y, y)), g.mul(x, y))]


def _counts(g, planes, a):
    """For each row and for each column of one plane, how many of its pixels are above (or, "below", not above) `level`."""
    v = g.where("Greater", planes[0], a["level"], int(not a["below"]), int(a["below"]))
    return [_bytes(g, _along(g, v)), _bytes(g, _down(g, v), 2)]


def _sums(g, planes, a):
    """For each row and for each column, the sum of the pixels of the planes."""
    v = planes[0]
    for p in planes[1:]:
        v = g.add(v, p)
    return [_bytes(g, _along(g, v)), _bytes(g, _down(g, v), 2)]


def _framesad(g, planes, a):
    """The planes of a frame, and those of the frame before: for each row of each plane, the sum of the differences."""
    n = len(planes) // 2
    return [_bytes(g, _along(g, _distance(g, x, y))) for x, y in zip(planes[:n], planes[n:])] + list(planes[:n])


def _freeze(g, planes, a):
    """vf_freezedetect.c: the planes of a frame, those of the frame that later ones are compared with, and whether there is one.
    frozen: the sum of the differences of the two is at most `most`; if not, this frame is the one compared with from now on.
    Answered: the frozen flag as a pixel, the planes to compare with and that there is one."""
    n = len(planes) // 2
    new, old, seen = planes[:n], planes[n:2 * n], planes[2 * n]
    total = None
    for x, y in zip(new, old):
        d = _down(g, _along(g, _distance(g, x, y)))
        total = d if total is None else g.add(total, d)
    frozen = g.where("Greater", total, a["most"], 0, g.where("Greater", seen, 0, 1, 0))
    kept = []
    for x, y in zip(new, old):
        by = g.pick(g.pick(frozen, 2, [0] * x.h), 3, [0] * x.w)
        kept.append(g.clamp(g.where("Greater", by, 0, y, x)))
    return [g.clamp(frozen), *kept, g.flat(1, 1, 1)]


def _motion(g, planes, a):
    """vf_vmafmotion.c: the plane blurred by five taps down and then across, in integers, and for each row the sum of its
    differences from the blurred one before, which comes and goes as a low and a high byte of each pixel."""
    v, low, high = planes
    taps = list(a["taps"])

    def blur(v, axis, shift):
        n = v.size[axis - 2]
        total = None
        for k, weight in enumerate(taps):
            places = [abs(i - 2 + k) for i in range(n)]
            got = g.mul(g.pick(v, axis, [p if p < n else 2 * n - 1 - p for p in places]), weight)
            total = got if total is None else g.add(total, got)
        return g.shr(total, shift)
    made = blur(blur(v, 2, 8), 3, 15)
    last = g.add(g.mul(high, 256), low)
    top = g.shr(made, 8)
    return [_bytes(g, _along(g, _distance(g, made, last))), g.clamp(g.sub(made, g.mul(top, 256))), g.clamp(top)]


def _absd(g, a, b):
    return g.sub(g.max(a, b), g.min(a, b))


def _ints(g, vals):
    """Images of int32 numbers that are not negative, side by side, each number as its four bytes."""
    return g.beside(*(_bytes(g, v) for v in vals))


def _idet(g, planes, a):
    """vf_idet.c: the planes of a frame, those of the frame before it and of the one before that, and how many frames there
    were (0, 1 or 2, one pixel). For each row 2..h-3 of each plane of 5 rows or more, seven sums: of the frame before as the
    current one, its combing against the frame before it and against this one, against itself, and its change (halved); and of
    this frame as the current one (for the last frame, behind which it is again), against the one before, itself, the change."""
    n = len(planes) // 3
    new, last, before, count = planes[:n], planes[n:2 * n], planes[2 * n:3 * n], planes[3 * n]

    def chosen(least, x, y):
        by = g.pick(g.pick(count, 2, [0] * y.h), 3, [0] * y.w)
        return g.where("Greater", by, least, x, y)
    sums = []
    for x, y, z in zip(new, last, before):
        if x.h >= 5:
            def own(v):
                return g.pick(v, 2, range(2, v.h - 2))

            def around(v):
                return g.add(g.pick(v, 2, range(1, v.h - 3)), g.pick(v, 2, range(3, v.h - 1)))

            def total(u, v):
                return _along(g, _absd(g, u, v))
            prev, start = chosen(1, z, y), chosen(0, y, x)
            mine, its = around(y), around(x)
            sums.append(_ints(g, [total(mine, g.mul(own(prev), 2)), total(mine, g.mul(own(x), 2)), total(mine, g.mul(own(y), 2)),
                                  total(own(y), own(prev)), total(its, g.mul(own(start), 2)), total(its, g.mul(own(x), 2)),
                                  total(own(x), own(start))]))
    more = g.clamp(g.add(count, 1), 0, 2)
    return [*sums, *new, *last, more]  # this frame is the one before the next


def _siti(g, planes, a):
    """vf_siti.c: the first plane, in full range, and for each pixel inside it x*x + y*y of its Sobel operator, three bytes
    that are not beside one another (all the lowest first, then the middle ones, then the highest)."""
    v = planes[0]
    if not a["full"]:
        v = g.clamp(g.table([255 * min(max(i - 16, 0), 219) // 219 for i in range(256)], v))
    w, h = v.w, v.h

    def rows(u, k):
        return g.pick(u, 2, range(k, u.h - 2 + k))

    def cols(u, k):
        return g.pick(u, 3, range(k, u.w - 2 + k))
    across = g.add(g.add(rows(v, 0), rows(v, 2)), g.mul(rows(v, 1), 2))
    x = g.sub(cols(across, 0), cols(across, 2))
    down = g.add(g.add(cols(v, 0), cols(v, 2)), g.mul(cols(v, 1), 2))
    y = g.sub(rows(down, 0), rows(down, 2))
    m = g.add(g.mul(x, x), g.mul(y, y))
    parts = []
    for _ in range(3):
        high = g.shr(m, 8)
        parts.append(g.clamp(g.sub(m, g.mul(high, 256))))
        m = high
    return [v, g.beside(*parts)]


def _bordered(g, v, top, bottom, left, right):
    """With these many rows and columns of zeros around it."""
    if left or right:
        v = g.beside(*([g.flat(v.h, left, 0)] if left else []), v, *([g.flat(v.h, right, 0)] if right else []))
    if top:
        v = g.stack(g.flat(top, v.w, 0), v)
    return g.stack(v, g.flat(bottom, v.w, 0)) if bottom else v


def _blur(g, planes, a):
    """vf_blurdetect.c up to its edges: the plane after the Gaussian blur, the edges (the gradient's strength where it is a
    largest one across its direction, clamped, and where the thresholds keep it) and the direction of each pixel."""
    src = planes[0]
    h, w = src.h, src.w
    soft = src
    if h > 4 and w > 4:
        def part(v, dy, dx):
            return g.pick(g.pick(v, 2, range(2 + dy, h - 2 + dy)), 3, range(2 + dx, w - 2 + dx))
        total = None
        for dy, weights in enumerate(((15, 12, 5), (12, 9, 4), (5, 4, 2))):
            for sy in {dy, -dy}:
                for dx in (-2, -1, 0, 1, 2):
                    t = g.mul(part(src, sy, dx), weights[abs(dx)])
                    total = t if total is None else g.add(total, t)
        inner = g.clamp(g.div(total, 159))
        middle = g.pick(src, 2, range(2, h - 2))
        middle = g.beside(g.pick(middle, 3, [0, 1]), inner, g.pick(middle, 3, [w - 2, w - 1]))
        soft = g.stack(g.stack(g.pick(src, 2, [0, 1]), middle), g.pick(src, 2, [h - 2, h - 1]))

    def rows(u, k):
        return g.pick(u, 2, range(k, u.h - 2 + k))

    def cols(u, k):
        return g.pick(u, 3, range(k, u.w - 2 + k))
    x = g.add(g.add(rows(soft, 0), rows(soft, 2)), g.mul(rows(soft, 1), 2))
    gx = g.sub(cols(x, 2), cols(x, 0))
    y = g.add(g.add(cols(soft, 0), cols(soft, 2)), g.mul(cols(soft, 1), 2))
    gy = g.sub(rows(y, 2), rows(y, 0))
    ax = g.max(gx, g.mul(gx, -1))
    strength = g.add(ax, g.max(gy, g.mul(gy, -1)))
    ay = g.mul(g.where("Greater", g.mul(gx, -1), 0, g.mul(gy, -1), gy), 65536)
    low, high = g.mul(ax, 27146), g.mul(ax, 158218)
    below, under = g.mul(low, -1), g.mul(high, -1)
    way = g.where("Greater", ay, low, g.where("Greater", high, ay, 1, 3),
                  g.where("Greater", low, ay,
                          g.where("Greater", ay, below, 2, g.where("Greater", ay, under, g.where("Greater", below, ay, 0, 3), 3)), 3))

    def beside(row, col):
        """The strength at row and col from each pixel's place minus one, 0 on the border of the plane."""
        down, across = [i + row - 1 for i in range(h - 2)], [j + col - 1 for j in range(w - 2)]
        v = g.pick(g.pick(strength, 2, [min(max(i, 0), h - 3) for i in down]), 3, [min(max(j, 0), w - 3) for j in across])
        if row != 1:
            v = g.where("Greater", g.striped([int(0 <= i < h - 2) for i in down], w - 2), 0, v, 0)
        if col != 1:
            v = g.where("Greater", g.cols([int(0 <= j < w - 2) for j in across], h - 2), 0, v, 0)
        return v

    pairs = (((2, 0), (0, 2)), ((0, 0), (2, 2)), ((1, 0), (1, 2)))  # way 3 (vertical: (0, 1), (2, 1)) is apart
    one = [beside(*p[0]) for p in pairs] + [beside(0, 1)]
    two = [beside(*p[1]) for p in pairs] + [beside(2, 1)]

    def of(four):
        return g.where("Greater", way, 1, g.where("Greater", way, 2, four[3], four[2]), g.where("Greater", way, 0, four[1], four[0]))
    largest = g.where("Greater", strength, of(one), g.where("Greater", strength, of(two), g.clamp(strength), 0), 0)
    strong = g.where("Greater", largest, a["high"], 1, 0)
    padded = _bordered(g, strong, 1, 1, 1, 1)
    near = None
    for dy in (0, 1, 2):
        for dx in (0, 1, 2):
            if (dy, dx) != (1, 1):
                v = g.pick(g.pick(padded, 2, range(dy, dy + h - 2)), 3, range(dx, dx + w - 2))
                near = v if near is None else g.max(near, v)
    edges = g.where("Greater", largest, a["high"], largest, g.where("Greater", largest, a["low"], g.where("Greater", near, 0, largest, 0), 0))
    return [soft, _bordered(g, g.clamp(edges), 1, 1, 1, 1), _bordered(g, g.clamp(way, 0, 3), 1, 1, 1, 1)]


def _hand(g, planes, a):
    """The planes as they are, for a Report that does the arithmetic itself."""
    return list(planes)


WRITTEN = {
    "hand": ((), _hand),
    "idet": ((), _idet),
    "siti": (("full",), _siti),
    "blur": (("low", "high"), _blur),
    "rowdiff": (("kind",), _rowdiff),
    "blocks": ((), _blocks),
    "counts": (("level", "below"), _counts),
    "sums": ((), _sums),
    "framesad": ((), _framesad),
    "freeze": (("most",), _freeze),
    "motion": (("taps",), _motion),
}
