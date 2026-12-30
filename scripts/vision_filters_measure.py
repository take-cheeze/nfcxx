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


def _hand(g, planes, a):
    """The planes as they are, for a Report that does the arithmetic itself."""
    return list(planes)


WRITTEN = {
    "hand": ((), _hand),
    "rowdiff": (("kind",), _rowdiff),
    "blocks": ((), _blocks),
    "counts": (("level", "below"), _counts),
    "sums": ((), _sums),
    "framesad": ((), _framesad),
    "freeze": (("most",), _freeze),
    "motion": (("taps",), _motion),
}
