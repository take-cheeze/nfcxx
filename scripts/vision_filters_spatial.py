"""ffmpeg's deblock as an ONNX operator: what the operators of scripts/vision_filters.py are for the others. Python
after ffmpeg 6.1.1's C, with the same operations in the same order: tested, not proved."""
import numpy as np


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


WRITTEN = {
    "deblock": (("block", "weak", "thresholds"), _deblock),
}
