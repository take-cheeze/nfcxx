"""ffmpeg filters for frames with alpha, scalers for pictures of few colours, and more, as exact arithmetic (scripts/vision_ints.py).

Operators of the domain nfcxx.ffmpeg like those of scripts/vision_filters.py, whose helpers they use. The numbers that do not
depend on the pixels are worked out by scripts/vision_ffmpeg_key.py. All from the source of libavfilter 6.1.1; nothing here is
proved: tests/lean-pathb/vision/front.py compares it with ffmpeg.
"""
import ctypes
import functools

import numpy as np

from vision_filters import _around, _clip, _distance, _join, _overlay, _pad


@functools.cache
def libm(name, n=1, kind=np.float64):
    """A function of the C library on Python's floats: numpy's own are not the same to the last bit."""
    f, c = getattr(ctypes.CDLL("libm.so.6"), name), {np.float32: ctypes.c_float, np.float64: ctypes.c_double}[kind]
    f.argtypes, f.restype = [c] * n, c
    return f


def _bit(g, op, a, b):
    """1 where a > b or a = b, else 0."""
    return g.where(op, a, b, 1, 0)


def _all(g, *bits):
    return functools.reduce(g.min, bits)


def _any(g, *bits):
    return functools.reduce(g.max, bits)


def _not(g, bit):
    return g.add(g.mul(bit, -1), 1)


def _whole(g, comps):
    """The four bytes of a pixel as one number, to compare pixels."""
    return g.add(g.sum([(c, 256 ** i) for i, c in enumerate(comps[:3])]), g.mul(g.add(comps[3], -128), 256 ** 3))


def _blocks(g, blocks):
    """An image of blocks of pixels, one block for each pixel: blocks[r][c] is the image of the pixels in row r and column c of each."""
    n, h, w = len(blocks), blocks[0][0].h, blocks[0][0].w

    def turns(size):
        return np.arange(n * size) // n + np.arange(n * size) % n * size
    rows = [g.pick(g.beside(*row), 3, turns(w)) for row in blocks]
    return g.pick(functools.reduce(g.stack, rows), 2, turns(h))


def _by(g, v, rows=None, cols=None):
    """An image times a number for each row and one for each column."""
    for values, shape in ((rows, (1, 1, -1, 1)), (cols, (1, 1, 1, -1))):
        if values is not None and any(x != 1 for x in values):
            ends = [int(a) * b for a in (min(values), max(values)) for b in (v.lo, v.hi)]
            v = g._new(v, min(ends), max(ends), "Mul", g.int(v), g.const(np.reshape(values, shape)))
    return v


def _luma(g, planes, hsub, vsub, floor=False):
    """The luma of the pixel from which each pixel of the chroma is made. floor: only of the whole ones."""
    y, u = planes[:2]
    h, w = (y.h >> vsub, y.w >> hsub) if floor else u.size
    return g.pick(g.pick(y, 2, range(0, h << vsub, 1 << vsub)), 3, range(0, w << hsub, 1 << hsub))


def _wide(g, v, like, hsub, vsub):
    """The chroma for each pixel of the luma."""
    return g.pick(g.pick(v, 2, np.arange(like.h) >> vsub), 3, np.arange(like.w) >> hsub)


# --- alpha

def _opaque(g, planes, a):
    return [g.flat(planes[0].h, planes[0].w, 255)]


def _off(g, planes, a):
    """How far a colour is from the key: table[least of (its distance squared - from) and what is outside of the table]."""
    n = None
    for v, key in zip(planes, a["color"]):
        d = g.add(v, -key)
        d = g._new(d, 0, max(d.lo ** 2, d.hi ** 2), "Mul", g.int(d), g.int(d))
        n = d if n is None else g.add(n, d)
    return g.table(a["table"], g.clamp(g.add(n, -a["first"]), 0, len(a["table"]) - 1))


def _colorkey(g, planes, a):
    return [_off(g, planes, a)]


def _colorhold(g, planes, a):
    t = _off(g, planes, a)
    grey, rest = g.mul(g.div(g.sum([(v, 1) for v in planes]), 3), t), g.add(g.mul(t, -1), 255)
    out = []
    for v in planes:
        s = g.clamp(g.shr(g.add(g.add(grey, g.mul(v, rest)), 127), 8))
        out.append(g.where("Greater", t, 0, s, v))
    return out


def _lumakey(g, planes, a):
    """alpha[luma], or the old alpha where that is -1."""
    y, old = planes
    t = g.table(a["alpha"], y)
    return [g.clamp(g.where("Equal", t, -1, old, t))]


def _hsv(g, y, u, v, a):
    """How far the pixels are from a colour in HSV, 0 to 255. saturation and hue (its cosine to the key's): tables over (u, v)."""
    at = g.sum([(u, 256), (v, 1)])
    sat, cos = g.real_table(a["saturation"], at), g.real_table(a["hue"], at)
    val = g.real_table(a["value"], y)
    s_key, v_key, near, blend = (np.float32(k) for k in a["key"])
    d = sat.square() * val.square() + s_key * s_key * (v_key * v_key) - sat * np.float32(2) * val * s_key * v_key * cos
    d = (d + (val - v_key).square()).max(0).sqrt()
    zero, full = g.flat(y.h, y.w, 0), g.flat(y.h, y.w, 255)
    if blend:
        full = ((d - near) / blend).clip(0, 1) * np.float32(255)
        full = full.byte()
    return g.above(near, d, zero, full)


def _hsvkey(g, planes, a):
    y, u, v = planes
    s = a["shrink"]
    return [_hsv(g, y, _wide(g, u, y, *s), _wide(g, v, y, *s), a)]


def _hsvhold(g, planes, a):
    s = a["shrink"]
    y = _luma(g, planes, *s, floor=True)
    chroma = [g.pick(g.pick(c, 2, range(y.h)), 3, range(y.w)) for c in planes[1:]]
    t = _hsv(g, y, *chroma, a)
    f = 1 - g.real(t) * np.float32(1 / np.float32(255))
    out = []
    for whole, c in zip(planes[1:], chroma):
        r = (g.real(g.add(c, -128)) * f + np.float32(128)).byte()
        out += _overlay(g, [whole, g.where("Greater", t, 0, r, c)], {"x": 0, "y": 0})
    return out


def _despill(g, planes, a):
    """R, G, B. screen: which of them is that of the screen."""
    r, green, b = colours = [g.real(v) / 255 for v in planes]
    f = np.float32
    blue = a["screen"] == 2
    screen, other = (b, green) if blue else (green, b)
    spill = (screen - (r * f(a["mix"]) + other * f(a["factor"]))).max(0)
    light = spill * f(a["brightness"])
    out = [((c + spill * f(k) + light).max(0) * f(255)).byte() for c, k in zip(colours, a["scales"])]
    return out + ([((1 - spill) * f(255)).byte()] if a["alpha"] else [])


# --- scalers for pictures of few colours

def _epx(g, planes, a):
    n, near = a["n"], [_around(g, v, "clamp") for v in planes]
    whole = [_whole(g, [v[i] for v in near]) for i in range(9)]
    same = functools.cache(lambda i, k: _bit(g, "Equal", whole[i], whole[k]))
    a_, b, c, d, e, f, k, h, i = range(9)

    def eq(x, y):
        return same(min(x, y), max(x, y))
    on = _all(g, _not(g, eq(b, h)), _not(g, eq(d, f)))
    corner = {p: _all(g, on, eq(*p)) for p in ((d, b), (b, f), (d, h), (h, f))}

    def side(p, x, q, y):
        return _any(g, _all(g, corner[p], _not(g, eq(e, x))), _all(g, corner[q], _not(g, eq(e, y))))
    if n == 2:
        made = [[(corner[d, b], d), (corner[b, f], f)], [(corner[d, h], d), (corner[h, f], f)]]
    else:
        made = [[(corner[d, b], d), (side((d, b), c, (b, f), a_), b), (corner[b, f], f)],
                [(side((d, b), k, (d, h), a_), d), None, (side((b, f), i, (h, f), c), f)],
                [(corner[d, h], d), (side((d, h), i, (h, f), k), h), (corner[h, f], f)]]
    return [_blocks(g, [[v[e] if m is None else g.where("Equal", m[0], 1, v[m[1]], v[e]) for m in row] for row in made]) for v in near]


def _yuv(g, r, green, b):
    """What xbr and hqx compare colours by."""
    x, z = g.sub(r, green), g.sub(b, green)

    def thousandth(v):  # towards 0
        return g.div(g.add(v, g.mul(_bit(g, "Greater", g.mul(v, -1), 0), 999)), 1000)
    y = g.div(g.sum([(r, 299), (green, 587), (b, 114)]), 1000)
    u, v = (thousandth(g.sum([(x, p), (z, q)])) for p, q in ((-169, 500), (500, -81)))
    return y, u, v


def _far(g, a, b):
    """|a - b| of images from -128 to 255."""
    return _abs(g, g.sub(a, b))


def _abs(g, v):
    v = g.max(v, g.mul(v, -1))
    v.lo = max(v.lo, 0)
    return v


def _groups(text):
    """Of `mask=want`: whether the neighbours of the mask that differ from the pixel are those of `want`."""
    return [[int(x, 16) for x in w.split("=")] for w in text.split()]


# The patterns of vf_hqx.c, by what they lead to
_LEFT, _UP = _groups("bf=37 db=13"), _groups("db=49 ef=6d")
_ALONE, _CORNER = _groups("0b=0b fe=4a fe=1a"), _groups("6f=2a 5b=0a bf=3a df=5a 9f=8a cf=8a ef=4e 3f=0e fb=5a bb=8a 7f=5a af=8a eb=8a")
_LEFT2, _UP2 = _groups("1b=03 4f=43 8b=83 6b=43"), _groups("4b=09 8b=89 1f=19 3b=19")
_SIDES, _SIDES2 = _groups("7e=2a ef=ab"), _groups("bf=8f 7e=0e")
_FAR_UP, _FAR_LEFT = _groups("f3=62 67=66 37=36 f3=f2 d7=d6 d7=16 0b=02"), _groups("0b=08 f9=68 6d=6c 3d=3c f9=f8 dd=dc dd=1c")
_ROUND = _groups("4f=4b 9f=1b 2f=0b be=0a ee=0a 7e=0a eb=4b 3b=1b")
_RULES = {  # for a pixel of the block: (patterns, the pair that has to differ too, the sixteenths of the pixel and of the neighbours 0, 1 and 3)
    2: {(0, 0): [(_LEFT, "15", (12, 0, 0, 4)), (_UP, "73", (12, 0, 4, 0)), (_ALONE, "31", (16, 0, 0, 0)), (_CORNER, "31", (12, 4, 0, 0)),
                 (_groups("0b=08"), "", (8, 4, 4, 0)), (_groups("0b=02"), "", (8, 4, 0, 4)), (_groups("2f=2f"), "", (14, 0, 1, 1)), (_LEFT, "", (10, 0, 4, 2)), (_UP, "", (10, 0, 2, 4)),
                 (_LEFT2, "", (12, 0, 0, 4)), (_UP2, "", (12, 0, 4, 0)), (_SIDES + _SIDES2, "", (4, 0, 6, 6)), (_groups("fb=6a 6f=6e 3f=3e fb=fa df=de df=1e"), "", (12, 4, 0, 0)),
                 (_groups("0a=00") + _ROUND, "", (8, 0, 4, 4)), ([], "", (12, 0, 2, 2))]},
    3: {(0, 0): [(_UP, "73", (12, 0, 4, 0)), (_LEFT, "15", (12, 0, 0, 4)), (_ALONE, "31", (16, 0, 0, 0)), (_CORNER, "31", (12, 4, 0, 0)), (_UP2, "", (12, 0, 4, 0)),
                 (_LEFT2, "", (12, 0, 0, 4)), (_SIDES + _SIDES2, "", (0, 0, 8, 8)), (_ROUND, "", (2, 0, 7, 7)), (_FAR_UP + _FAR_LEFT, "", (12, 4, 0, 0)), ([], "", (8, 0, 4, 4))],
        (0, 1): [(_groups("fe=de 9e=16 da=12 17=16 5b=12 bb=12"), "15", (16, 0, 0, 0)), (_groups("0f=0b 5e=0a fb=7b 3b=0b be=0a 7a=0a"), "31", (16, 0, 0, 0)),
                 (_SIDES2 + _LEFT, "", (4, 0, 12, 0)), (_groups("02=00 7c=28 ed=a9 f5=b4 d9=90"), "", (12, 0, 4, 0)),
                 (_groups("4f=4b fb=7b fe=7e 9f=1b 2f=0b be=0a 7e=0a fb=4b fb=db fe=de fe=56 57=56 97=16 3f=1e db=12 bb=12"), "", (14, 0, 2, 0)), ([], "", (16, 0, 0, 0))]},
    4: {(0, 0): [(_LEFT, "15", (10, 0, 0, 6)), (_UP, "73", (10, 0, 6, 0)), (_ALONE, "31", (16, 0, 0, 0)), (_CORNER, "31", (10, 6, 0, 0)), (_UP, "", (12, 0, 0, 4)), (_LEFT, "", (12, 0, 4, 0)),
                 (_LEFT2, "", (10, 0, 0, 6)), (_UP2, "", (10, 0, 6, 0)), (_groups("0f=0b 5e=0a 2b=0b be=0a 7a=0a ee=0a"), "", (0, 0, 8, 8)), (_FAR_UP + _FAR_LEFT, "", (10, 6, 0, 0)),
                 ([], "", (8, 0, 4, 4))],
        (0, 1): [(_LEFT, "15", (14, 0, 0, 2)), (_groups("0f=0b 2b=0b fe=4a fe=1a"), "31", (16, 0, 0, 0)), (_CORNER, "31", (12, 4, 0, 0)), (_groups("2f=2f"), "", (16, 0, 0, 0)),
                 (_groups("0a=00"), "", (10, 0, 4, 2)), (_groups("0b=08"), "", (10, 2, 4, 0)), (_groups("0b=09"), "", (10, 0, 6, 0)), (_LEFT, "", (4, 0, 12, 0)), (_SIDES, "", (4, 0, 8, 4)),
                 (_SIDES2, "", (0, 0, 10, 6)), (_LEFT2, "", (14, 0, 0, 2)), (_FAR_UP, "", (12, 4, 0, 0)), (_ROUND, "", (8, 0, 8, 0)), ([], "", (12, 0, 4, 0))],
        (1, 0): [(_UP, "73", (14, 0, 2, 0)), (_groups("0f=0b 2b=0b fe=4a fe=1a"), "31", (16, 0, 0, 0)), (_CORNER, "31", (12, 4, 0, 0)), (_groups("2f=2f"), "", (16, 0, 0, 0)),
                 (_groups("0a=00"), "", (10, 0, 2, 4)), (_groups("0b=02"), "", (10, 2, 0, 4)), (_groups("0b=03"), "", (10, 0, 0, 6)), (_UP, "", (4, 0, 0, 12)), (_SIDES2, "", (4, 0, 4, 8)),
                 (_SIDES, "", (0, 0, 6, 10)), (_UP2, "", (14, 0, 2, 0)), (_FAR_LEFT, "", (12, 4, 0, 0)), (_ROUND, "", (8, 0, 0, 8)), ([], "", (12, 0, 0, 4))],
        (1, 1): [(_groups("7f=2b ef=ab bf=8f 7f=0f"), "31", (16, 0, 0, 0)), (_CORNER, "31", (14, 2, 0, 0)), (_groups("0b=03"), "", (14, 0, 0, 2)), (_groups("0b=09"), "", (14, 0, 2, 0)),
                 (_groups("0a=00") + _SIDES + _SIDES2, "", (12, 0, 2, 2)), (_FAR_UP + _FAR_LEFT, "", (14, 2, 0, 0)), ([], "", (16, 0, 0, 0))]},
}
_PAIRS = [(4, i) for i in range(9) if i != 4] + [(1, 5), (3, 7), (1, 3), (5, 7)]


@functools.cache
def _hqx_tables(n):
    """{(row, column) of the block: [(neighbour, its sixteenths, a table over which of _PAIRS differ)]}: the rules, for the block turned
    or mirrored so that the pixel is one of theirs."""
    at = np.arange(1 << len(_PAIRS))
    differ = {frozenset(p): at >> i & 1 for i, p in enumerate(_PAIRS)}
    square, out = np.arange(9).reshape(3, 3), {}
    # What is turned: hq3x also turns by a quarter, as its rules are for the corner and the pixel after it
    turns = [lambda m: m, np.fliplr, np.flipud, lambda m: m[::-1, ::-1]] if n != 3 else [np.rot90, lambda m: m, lambda m: np.rot90(m, 3), lambda m: np.rot90(m, 2)]
    for turn in turns:
        near, places = turn(square).ravel(), turn(np.arange(n * n).reshape(n, n))
        pattern = sum(differ[frozenset((4, int(near[q])))] << (q - (q > 4)) for q in range(9) if q != 4)
        for (r, c), rules in _RULES[n].items():
            w = np.zeros((4, len(at)), int)
            for groups, pair, weights in reversed(rules):
                hit = functools.reduce(np.logical_or, [pattern & mask == want for mask, want in groups]) if groups else np.ones(len(at), bool)
                if pair:
                    hit = hit & (differ[frozenset(int(near[int(q)]) for q in pair)] == 1)
                w = np.where(hit, np.array(weights)[:, None], w)
            out[divmod(int(places[r, c]), n)] = [(int(near[q]), k.tolist()) for q, k in zip((4, 0, 1, 3), w) if k.any()]
    return out


def _hqx(g, planes, a):
    """R, G, B and alpha."""
    near = [_around(g, v, "clamp") for v in planes]
    yuv = list(zip(*(_around(g, v, "clamp") for v in _yuv(g, *planes[:3]))))

    def differ(i, k):
        d = [g.add(_far(g, p, q), -t) for p, q, t in zip(yuv[i], yuv[k], (48, 7, 6))]
        return _bit(g, "Greater", _any(g, *d), 0)
    at = g.sum([(differ(*p), 1 << i) for i, p in enumerate(_PAIRS)])
    n, tables, made = a["n"], _hqx_tables(a["n"]), {}
    for place, weights in tables.items():
        w = [(i, g.table(k, at)) for i, k in weights]
        made[place] = []
        for v in near:
            made[place].append(g.clamp(g.shr(functools.reduce(g.add, [g.mul(v[i], k) for i, k in w]), 4)))
    if n == 3:
        made[1, 1] = [v[4] for v in near]
    return [_blocks(g, [[made[r, c][k] for c in range(n)] for r in range(n)]) for k in range(len(planes))]


# The neighbours that each of the four turns of xbr looks at, and the pixels of the block it changes: the arguments in vf_xbr.c
_XBR = [s.split() for s in ("PE PI PH PF PG PC PD PB PA G5 C4 G0 D0 C1 B1 F4 I4 H5 I5 A0 A1", "PE PC PF PB PI PA PH PD PG I4 A1 I5 H5 A0 D0 B1 C1 F4 C4 G5 G0",
                            "PE PA PB PD PC PG PF PH PI C1 G0 C4 F4 G5 H5 D0 A0 B1 A1 I4 I5", "PE PG PD PH PA PI PB PF PC A0 I5 A1 B1 I4 F4 H5 G5 D0 G0 C1 C4")]
_XBR_AT = {2: ((0, 1, 2, 3), (2, 0, 3, 1), (3, 2, 1, 0), (1, 3, 0, 2)),
           3: ((0, 1, 2, 3, 4, 5, 6, 7, 8), (6, 3, 0, 7, 4, 1, 8, 5, 2), (8, 7, 6, 5, 4, 3, 2, 1, 0), (2, 5, 8, 1, 4, 7, 0, 3, 6)),
           # in the order N15 N14 N11 N3 N7 N10 N13 N12 of FILT4
           4: ((15, 14, 11, 3, 7, 10, 13, 12), (3, 7, 2, 0, 1, 6, 11, 15), (0, 1, 4, 12, 8, 5, 2, 3), (12, 8, 13, 15, 14, 9, 4, 0))}
# For each kind of edge (none, weak, diagonal, left, up, both) the eighths of the new colour, by the place in _XBR_AT; and, where the
# kind is `both`, the place whose colour is taken
_XBR_MIX = {2: ({3: (0, 4, 4, 6, 6, 7), 2: (0, 0, 0, 2, 0, 2), 1: (0, 0, 0, 0, 2, 2)}, {1: 2}),
            3: ({8: (0, 4, 7, 8, 8, 8), 7: (0, 0, 1, 6, 2, 6), 6: (0, 0, 0, 2, 0, 2), 5: (0, 0, 1, 2, 6, 6), 2: (0, 0, 0, 0, 2, 2)}, {5: 7, 2: 6}),
            4: ({0: (0, 4, 8, 8, 8, 8), 1: (0, 0, 4, 8, 6, 8), 2: (0, 0, 4, 6, 8, 8), 6: (0, 0, 0, 6, 0, 6), 7: (0, 0, 0, 2, 0, 2),
                 5: (0, 0, 0, 2, 2, 2), 3: (0, 0, 0, 0, 2, 2), 4: (0, 0, 0, 0, 6, 6)}, {5: 7, 3: 7, 4: 6})}


def _xbr(g, planes, a):
    """B, G, R and a byte that is only compared; after a blend it is 0."""
    n = a["n"]
    rows, cols = ({d: _clip(np.arange(size) + d, size) for d in range(-2, 3)} for size in planes[0].size)
    places = {"B1": (-2, 0), "PB": (-1, 0), "PE": (0, 0), "PH": (1, 0), "H5": (2, 0), "A1": (-2, -1), "PA": (-1, -1), "PD": (0, -1), "PG": (1, -1), "G5": (2, -1),
              "A0": (-1, -2), "D0": (0, -2), "G0": (1, -2), "C1": (-2, 1), "PC": (-1, 1), "PF": (0, 1), "PI": (1, 1), "I5": (2, 1), "C4": (-1, 2), "F4": (0, 2), "I4": (1, 2)}
    get = functools.cache(lambda name: [g.pick(g.pick(v, 2, rows[places[name][0]]), 3, cols[places[name][1]]) for v in planes])
    whole = functools.cache(lambda name: _whole(g, get(name)))
    # The distances between two neighbours are those between two pixels of the image, some way apart
    colours = _yuv(g, planes[2], planes[1], planes[0])
    moved = functools.cache(lambda name: [g.pick(g.pick(v, 2, rows[places[name][0]]), 3, cols[places[name][1]]) for v in colours])
    apart = functools.cache(lambda x, y: g.sum([(_far(g, p, q), 1) for p, q in zip(moved(x), moved(y))]))

    def df(x, y):
        return apart(*sorted((x, y)))
    near = functools.cache(lambda x, y: _bit_less(g, df(x, y), 155))

    def eq(x, y):
        return near(*sorted((x, y)))

    def ne(x, y):
        return _not(g, eq(x, y))
    other = functools.cache(lambda x, y: _not(g, _bit(g, "Equal", whole(x), whole(y))))
    now = [get("PE")] * (n * n)
    for names, at in zip(_XBR, _XBR_AT[n]):
        pe, pi, ph, pf, pg, pc, pd, pb, _, _, _, _, _, _, _, f4, i4, h5, i5, _, _ = names
        e = g.sum([(df(pe, pc), 1), (df(pe, pg), 1), (df(pi, h5), 1), (df(pi, f4), 1), (df(ph, pf), 4)])
        i = g.sum([(df(ph, pd), 1), (df(ph, i5), 1), (df(pf, i4), 1), (df(pf, pb), 1), (df(pe, pi), 4)])
        on = _all(g, other(pe, ph), other(pe, pf), _not(g, _bit(g, "Greater", e, i)))
        if n == 3:
            away = _any(g, _all(g, ne(pf, pb), ne(pf, pc)), _all(g, ne(ph, pd), ne(ph, pg)))
            behind = _any(g, _all(g, ne(pf, f4), ne(pf, i4)), _all(g, ne(ph, h5), ne(ph, i5)))
        else:
            away, behind = _all(g, ne(pf, pb), ne(ph, pd)), _all(g, ne(pf, i4), ne(ph, i5))
        strong = _all(g, on, _bit(g, "Greater", i, e), _any(g, away, _all(g, eq(pe, pi), behind), eq(pe, pg), eq(pe, pc)))
        ke, ki = df(pf, pg), df(ph, pc)
        left = _all(g, _not(g, _bit(g, "Greater", g.mul(ke, 2), ki)), other(pe, pg), other(pd, pg))
        up = _all(g, _not(g, _bit(g, "Greater", g.mul(ki, 2), ke)), other(pe, pc), other(pb, pc))
        kind = g.add(on, g.mul(strong, g.sum([(left, 1), (up, 2)], 1)))
        to_f = _bit(g, "Greater", df(pe, pf), df(pe, ph))
        px = [g.where("Equal", to_f, 1, y, x) for x, y in zip(get(pf), get(ph))]
        mix, source = _XBR_MIX[n]
        new = list(now)
        for k, eighths in mix.items():
            w, rest = (g.table(t, kind) for t in (eighths, [8 - e for e in eighths]))
            old = now[at[k]]
            if k in source:
                old = [g.where("Equal", kind, 5, y, x) for x, y in zip(old, now[at[source[k]]])]
            each = []
            for x, y in zip(old[:3], px):
                v = g.clamp(g.shr(g.add(g.mul(x, rest), g.mul(y, w)), 3))
                each.append(g.where("Equal", w, 4, g.add(g.shr(x, 1), g.shr(y, 1)), v) if 4 in eighths else v)
            each.append(g.where("Equal", w, 0, old[3], g.where("Equal", w, 8, px[3], 0) if 8 in eighths else 0))
            new[at[k]] = each
        now = new
    return [_blocks(g, [[now[r * n + c][k] for c in range(n)] for r in range(n)]) for k in range(4)]


def _bit_less(g, a, b):
    """1 where a < b, a number."""
    return _bit(g, "Greater", g.mul(a, -1), -b)


# --- colours

def _monochrome(g, planes, a):
    """The luma times how near the chroma is to a colour, as far as `mix` of the luma says."""
    y, u, v = planes
    f = g.real_table(a["near"], g.sum([(_wide(g, u, y, *a["shrink"]), 256), (_wide(g, v, y, *a["shrink"]), 1)]))
    level, mix, rest = (g.real_table(a[k], y) for k in ("level", "mix", "rest"))
    return [((rest + mix * f * level) * np.float32(255)).nearest(), g.flat(u.h, u.w, 128), g.flat(v.h, v.w, 128)]


def _chromanr(g, planes, a):
    """The mean of the chroma near by, of pixels of a like colour."""
    (hsub, vsub), (sx, sy), (stepx, stepy) = a["shrink"], a["size"], a["step"]
    y, u, v = _luma(g, planes, hsub, vsub), *planes[1:]

    def places(n, size, step):
        """The rows or columns of the i-th place of each window, and whether there is one."""
        if step == 1:
            at = [np.arange(n) + d for d in range(-size, size + 1)]
        else:
            at = [np.maximum(np.arange(n) - size, 0) + k * step for k in range(2 * size // step + 1)]
        out = [(_clip(i, n), ((i >= 0) & (i < n) & (i <= np.arange(n) + size)).astype(int)) for i in at]
        return [(i, there) for i, there in out if there.any()]
    su, sv, count = [u], [v], []
    for r, there in places(u.h, sy, stepy):
        rows = [g.pick(p, 2, r) for p in (y, u, v)]
        for c, here in places(u.w, sx, stepx):
            near = [g.pick(p, 3, c) for p in rows]
            d = [_distance(g, p, q) for p, q in zip((y, u, v), near)]
            if a["euclidean"]:
                d = [g._new(x, 0, 255 ** 2, "Mul", g.int(x), g.int(x)) for x in d]
            hit = _by(g, _bit_less(g, g.sum([(x, 1) for x in d]), a["threshold"]), there, here)
            count.append(hit)
            su.append(g.mul(near[1], hit))
            sv.append(g.mul(near[2], hit))
    n = g.add(functools.reduce(g.add, count), 1)
    return [planes[0], *(g.over(g.add(functools.reduce(g.add, s), g.shr(n, 1)), n, 255) for s in (su, sv))]


def _yaepblur(g, planes, a):
    v, r, sigma = planes[0], a["radius"], a["sigma"]
    wide = _pad(g, [v], {"x": r, "y": r, "width": v.w + 2 * r, "height": v.h + 2 * r, "value": 0})[0]
    n = 2 * r + 1
    count = [np.minimum(np.arange(k) + r + 1, k) - np.maximum(np.arange(k) - r, 0) for k in v.size]

    def total(p):
        for axis, k in ((2, v.h), (3, v.w)):
            p = g.fir(p, axis, np.arange(k)[:, None] + np.arange(n), np.ones((k, n), int))
        p.hi = int(count[0].max() * count[1].max()) * wide.hi ** (2 if p.hi > 255 * n * n else 1)
        return p
    s, squares = total(wide), total(g._new(wide, 0, wide.hi ** 2, "Mul", g.int(wide), g.int(wide)))
    one = g.flat(v.h, v.w, 1)
    c = _by(g, one, count[0], count[1])
    mean = g.over(s, c, 255)
    rest = g.clamp(g.sub(s, g.mul(mean, c)), 0, c.hi - 1)
    square = g.add(g.mul(mean, s), g.over(g.mul(rest, s), c, 255 * c.hi))  # s * s / c
    var = g.clamp(g.sub(squares, square), 0, 65025 * c.hi // 4 + c.hi)
    var = g.over(var, c, 65025 // 4 + 1)
    return [g.over(g.add(g.mul(mean, sigma), g.mul(var, v)), g.add(var, sigma), 255)]


# --- edges

_BLUR = np.array([[2, 4, 5, 4, 2], [4, 9, 12, 9, 4], [5, 12, 15, 12, 5], [4, 9, 12, 9, 4], [2, 4, 5, 4, 2]])


def _edgedetect(g, planes, a):
    v, low, high = planes[0], a["low"], a["high"]
    if min(v.size) < 5:
        raise ValueError(f"edgedetect: a plane of {v.w}x{v.h}")

    def at(p, y, x, m):
        """The pixels y rows down and x columns to the right of those that are m or more from the edge."""
        return g.pick(g.pick(p, 2, range(m + y, p.h - m + y)), 3, range(m + x, p.w - m + x))
    lines = [g.pick(v, 2, range(2 + d, v.h - 2 + d)) for d in range(-2, 3)]
    pairs = [g.add(lines[0], lines[4]), g.add(lines[1], lines[3]), lines[2]]
    wide = np.arange(v.w - 4)[:, None] + np.arange(5)
    s = [g.fir(p, 3, wide, np.tile(w, (v.w - 4, 1))) for p, w in zip(pairs, _BLUR[:3])]
    inner = g.div(functools.reduce(g.add, s), 159)
    v = _overlay(g, [v, inner], {"x": 2, "y": 2})[0]
    near = {(y, x): at(v, y, x, 1) for y in (-1, 0, 1) for x in (-1, 0, 1)}
    gx = g.sum([(near[y, x], x * (2 - abs(y))) for y in (-1, 0, 1) for x in (-1, 1)])
    gy = g.sum([(near[y, x], y * (2 - abs(x))) for y in (-1, 1) for x in (-1, 0, 1)])
    ax, ay = (_abs(g, p) for p in (gx, gy))
    size = g.add(ax, ay)

    # directions: with gx made positive, |gy| against two angles. 2^16 * gy, 27146 * gx and 158218 * gx are below 2^28
    flat = g.sub(g.mul(ax, 27146), g.mul(ay, 65536))
    steep = g.sub(g.mul(ax, 158218), g.mul(ay, 65536))
    horizontal, slanted = _bit(g, "Greater", flat, 0), _all(g, _bit(g, "Greater", g.mul(flat, -1), 0), _bit(g, "Greater", steep, 0))
    down = _bit(g, "Greater", g.mul(gx, gy), 0)

    def bordered(p, m=1):
        """With 0 around it, for the neighbours; p may be more than a byte."""
        rows, cols = (np.arange(-m, k + m) for k in p.size)
        out = g.pick(g.pick(p, 2, _clip(rows, p.h)), 3, _clip(cols, p.w))
        return _by(g, out, ((rows >= 0) & (rows < p.h)).astype(int), ((cols >= 0) & (cols < p.w)).astype(int))
    around = bordered(size)
    most = [_all(g, *(_bit(g, "Greater", size, at(around, y * d, x * d, 1)) for d in (1, -1))) for y, x in ((1, -1), (1, 1), (0, 1), (1, 0))]
    keep = g.where("Equal", horizontal, 1, most[2], g.where("Equal", slanted, 1, g.where("Equal", down, 1, most[1], most[0]), most[3]))
    kept = g.where("Equal", keep, 1, g.clamp(size), 0)
    # the pixels at the edge are 0, and so not above `high`
    strong = bordered(_bit(g, "Greater", kept, high))
    beside = _any(g, *(at(strong, y, x, 1) for y in (-1, 0, 1) for x in (-1, 0, 1) if (y, x) != (0, 0)))
    found = _any(g, at(strong, 0, 0, 1), _all(g, beside, _bit(g, "Greater", kept, low)))
    out = bordered(g.where("Equal", found, 1, kept, 0))
    return [g.shr(g.add(out, planes[0]), 1) if a["mix"] else out]


# --- parts of the frame

def _delogo(g, planes, a):
    """The inside of a box, made of the pixels of its edges."""
    v, x1, y1, x2, y2 = planes[0], *a["box"]
    n, m = np.arange(1, x2 - x1), np.arange(1, y2 - y1)
    if not len(n) or not len(m):
        return [v]
    w, h = x2 - x1, y2 - y1

    def line(axis, where, along):
        """Three pixels of a row or a column of the box, for each place in it."""
        p = g.pick(v, axis, [where])
        return functools.reduce(g.add, [g.pick(p, 5 - axis, along + d) for d in (-1, 0, 1)])
    left, right = (g.pick(line(3, x, y1 + m), 3, [0] * len(n)) for x in (x1, x2))
    top, bottom = (g.pick(line(2, y, x1 + n), 2, [0] * len(m)) for y in (y1, y2))
    c, r = m * (h - m), n * (w - n)
    s = functools.reduce(g.add, [_by(g, p, i, k) for p, i, k in ((left, c, w - n), (right, c, n), (top, h - m, r), (bottom, m, r))])
    one = g.flat(len(m), len(n), 1)
    weight = g.mul(g.add(g.mul(_by(g, one, c, None), w), g.mul(_by(g, one, None, r), h)), 3)
    if 256 * weight.hi >= 2 ** 31:
        raise ValueError(f"delogo: a box of {w}x{h} makes numbers above 32 bits")
    s.hi = 255 * weight.hi
    inside = g.over(g.add(s, g.shr(weight, 1)), weight, 255)
    if a["show"]:
        inside = _by(g, inside, (m > 1) & (m < h - 1), (n > 1) & (n < w - 1))
    return _overlay(g, [v, inside], {"x": x1 + 1, "y": y1 + 1})


def _whole_plane(g, v, how):
    """The sum, the least or the largest of all of an image, as an image of one pixel: its halves are joined until one is left."""
    for axis in (3, 2):
        while (n := v.size[axis - 2]) > 1:
            half = (n + 1) // 2  # the halves and not every other one: rows of places beside each other are read fastest
            a, b = (g.pick(v, axis, index) for index in (range(half), list(range(half, n)) + [n - 1] * (n % 2)))
            if how == "sum":
                if n % 2:  # the one without a partner was taken twice
                    keep = [1] * (half - 1) + [0]
                    b = _by(g, b, *((keep, None) if axis == 2 else (None, keep)))
                v = g.add(a, b)
            else:
                v = (g.min if how == "min" else g.max)(a, b)
    return v


def _spread(g, v, like):
    """An image of one pixel, at every place of an image like `like`."""
    return g.pick(g.pick(v, 2, [0] * like.h), 3, [0] * like.w)


def _maskfun(g, planes, a):
    """Pixels up to `low` become 0, those above `high` 255; a frame whose chosen planes add up to `limit` or more is all `fill`."""
    out = [g.where("Greater", v, a["low"], g.where("Greater", v, a["high"], 255, v), 0) if on else v for v, on in zip(planes, a["chosen"])]
    if a["limit"] < 0:  # no sum of pixels reaches it
        return out
    total = None
    for v, on in zip(planes, a["chosen"]):
        if on:
            s = _whole_plane(g, v, "sum")
            s.hi = min(s.hi, 255 * v.h * v.w)
            total = s if total is None else g.add(total, g.pick(s, 2, [0]))
    return [g.where("Greater", _spread(g, total, v), a["limit"] - 1, a["fill"], o) for v, o in zip(planes, out)]


def _normalize(g, planes, a):
    """R, G, B stretched from the frame's own least and largest of them to those asked for, as vf_normalize.c does in float."""
    f32 = np.float32
    low = [_whole_plane(g, v, "min") for v in planes]
    high = [_whole_plane(g, v, "max") for v in planes]
    independence, strength = (f32(x) for x in a["mix"])
    linked, kept = f32(1) - independence, f32(1) - strength
    out = []
    for c, v in enumerate(planes):
        lo, hi = (g.real(_spread(g, e[c], v)) for e in (low, high))
        of_all = [g.real(_spread(g, functools.reduce(g.min if e is low else g.max, e), v)) for e in (low, high)]
        near, far = (x * independence + y * linked for x, y in zip((lo, hi), of_all))
        black, white = (f32(a[k][c]) * strength for k in ("black", "white"))
        start, end = lo * kept + black, hi * kept + white
        width = far - near
        scale = (end - start) / width.max(f32(1e-20))
        stretched = ((g.real(v) - near) * scale + start + f32(.5)).byte()
        flat = start.int()
        flat = g.clamp(g.where("Greater", flat, 255, 0, flat))  # the table's 16 bits are cut to 8
        out.append(g.above(width, f32(0), stretched, flat))
    return out


def _checkerboard(g, planes, a):
    """Pixels of two images by turns, from left to right and from row to row."""
    v, q = planes
    both = g.beside(v, q)
    n = np.arange(2 * v.w)
    odd = np.arange(v.h) % 2
    first, second = (g.pick(both, 3, n // 2 + (n + k) % 2 * v.w) for k in (0, 1))
    return [g.pick(g.stack(first, second), 2, np.arange(v.h) + odd * v.h)]


def _anaglyph(g, planes, a):
    """R, G, B of the left and of the right picture -> R, G, B."""
    return [g.clamp(g.shr(g.sum(list(zip(planes, k))), 16)) for k in np.reshape(a["matrix"], (3, 6)).tolist()]


# --- tables over three colours

def _lut3d(g, planes, a, point=None):
    """R, G, B. at, part, step: for each value of each colour the number of the point before it, how far behind that it is, and what
    the next point's number is more; points: R, G and B of them. point: in place of these, a function of a point's number."""
    at, part, step = (np.reshape(a[k], (3, 256)) for k in ("at", "part", "step"))
    here = [g.table(t.tolist(), v) for t, v in zip(at, planes)]
    first = functools.reduce(g.add, here)
    if point is None:
        tables = np.reshape(a["points"], (3, -1)).astype(np.float32)
        tables = np.pad(tables, ((0, 0), (0, max(first.hi + sum(int(t.max()) for t in step) + 1 - tables.shape[1], 0))))  # as far as the sums may seem to go

        def point(i):
            i = g.clamp(i, 0, tables.shape[1] - 1)
            return [g.real_table(t, i) for t in tables]
    how = a["interp"]
    if how == "nearest":
        return [(c * np.float32(255)).byte() for c in point(first)]
    d = [g.real_table(t, v) for t, v in zip(part, planes)]
    s = [g.table(t.tolist(), v) for t, v in zip(step, planes)]
    points = {}

    def corner(name):
        if name not in points:
            points[name] = point(functools.reduce(g.add, [first] + [p for p, bit in zip(s, name) if bit == "1"]))
        return points[name]
    (r, green, b), c0, c1 = d, corner("000"), corner("111")

    def greater(x, y, yes, no):
        return [g.real_where("Greater", x, y, p, q) for p, q in zip(yes, no)]

    # the order of the parts is that of the bytes, unless two values of a colour have the same part: so the parts themselves, as numbers
    key = [g.table(t.tolist(), v) for t, v in zip(np.unique(part, return_inverse=True)[1].reshape(3, 256), planes)]
    if how == "tetrahedral":
        most = g.max(g.max(*key[:2]), key[2])
        least = g.min(g.min(*key[:2]), key[2])

        def chosen(end, of):
            return g.where("Equal", key[0], end, of[0], g.where("Equal", key[1], end, of[1], of[2]))
        big = g.add(first, chosen(most, s))
        small = g.sub(functools.reduce(g.add, [first, *s]), chosen(least, s))
        x, z = r.max(green).max(b), r.min(green).min(b)
        y = r.max(green).min(r.min(green).max(b))
        out = [p * (1 - x) + q * (x - y) + t * (y - z) + u * z for p, q, t, u in zip(c0, point(big), point(small), c1)]
    elif how == "trilinear":
        def lerp(p, q, f):
            return [m + (k - m) * f for m, k in zip(p, q)]
        c = {i: lerp(corner("0" + i), corner("1" + i), r) for i in ("00", "10", "01", "11")}
        out = lerp(lerp(c["00"], c["10"], green), lerp(c["01"], c["11"], green), b)
    elif how == "pyramid":
        def part_of(x, i, y, k, z, j):
            """The pyramid whose top is c111: its last step is z's."""
            pi, pk, both = corner(i), corner(k), corner(j)
            terms = {"r": None, "g": None, "b": None}
            terms[z] = [p - q for p, q in zip(c1, both)]
            terms[x], terms[y] = [p - q for p, q in zip(pi, c0)], [p - q for p, q in zip(pk, c0)]
            return terms
        value = dict(zip("rgb", d))

        def sum_of(x, i, y, k, z, j, order):
            """order: which of the corners is taken from `both` first."""
            t = part_of(x, i, y, k, z, j)
            one, two = (corner(n) for n in order)
            return [c0[n] + t["r"][n] * r + t["g"][n] * green + t["b"][n] * b
                    + (corner(j)[n] - one[n] - two[n] + c0[n]) * value[order_of[z][0]] * value[order_of[z][1]] for n in range(3)]
        order_of = {"r": "gb", "g": "rb", "b": "rg"}
        first_ = sum_of("g", "010", "b", "001", "r", "011", ("001", "010"))
        second = sum_of("r", "100", "b", "001", "g", "101", ("001", "100"))
        third = sum_of("r", "100", "g", "010", "b", "110", ("100", "010"))
        kr, kg, kb = key
        in_first = _all(g, _bit(g, "Greater", kg, kr), _bit(g, "Greater", kb, kr))
        in_second = _all(g, _bit(g, "Greater", kr, kg), _bit(g, "Greater", kb, kg))
        out = greater(in_first, 0, first_, greater(in_second, 0, second, third))
    else:  # prism
        c = {n: corner(n) for n in ("001", "010", "011", "100", "101", "110")}
        one, two = [], []
        for n in range(3):
            q = {k: v[n] for k, v in c.items()}
            o, e = c0[n], c1[n]
            one.append(o + (q["001"] - o) * b + (q["101"] - q["001"]) * r + (q["010"] - o) * green
                       + (o - q["010"] - q["001"] + q["011"]) * b * green + (q["001"] - q["011"] - q["101"] + e) * r * green)
            two.append(o + (q["101"] - q["100"]) * b + (q["100"] - o) * r + (q["010"] - o) * green
                       + (q["100"] - q["110"] - q["101"] + e) * b * green + (o - q["010"] - q["100"] + q["110"]) * r * green)
        out = greater(key[2], key[0], one, two)
    return [(c * np.float32(255)).byte() for c in out]


def _morpho(g, planes, a):
    """Erosion, dilation and what is made of them, by an element that is the second image: its pixels of 128 and more, the middle
    one (rounded to the left and up) at the pixel; outside of the first image is nothing. vf_morpho.c; an empty element copies."""
    v, element = planes
    cx, cy = (element.w - 1) // 2, (element.h - 1) // 2
    ats = [(j, i) for j in range(element.h) for i in range(element.w)]
    ons = [_spread(g, g.pick(g.pick(element, 2, [j]), 3, [i]), v) for j, i in ats]

    def run(x, least):
        none, out = 255 if least else 0, None
        for (j, i), on in zip(ats, ons):
            moved = x
            for axis, d in ((2, j - cy), (3, i - cx)):
                n = moved.size[axis - 2]
                if not d:
                    continue
                if abs(d) >= n:
                    moved = g.flat(moved.h, moved.w, none)
                    break
                kept = g.pick(moved, axis, range(max(d, 0), n + min(d, 0)))
                beyond = g.flat(*((abs(d), moved.w) if axis == 2 else (moved.h, abs(d))), none)
                moved = _join(g, axis, [kept, beyond] if d > 0 else [beyond, kept])
            moved = g.where("Greater", on, 127, moved, none)
            out = moved if out is None else (g.min if least else g.max)(out, moved)
        return out

    mode = a["mode"]
    if mode in ("erode", "dilate"):
        out = run(v, mode == "erode")
    elif mode in ("open", "tophat"):
        out = run(run(v, True), False)
    elif mode in ("close", "blackhat"):
        out = run(run(v, False), True)
    else:  # gradient
        out = g.clamp(g.sub(run(v, False), run(v, True)))
    if mode == "tophat":
        out = g.clamp(g.sub(v, out))
    elif mode == "blackhat":
        out = g.clamp(g.sub(out, v))
    largest = _spread(g, _whole_plane(g, element, "max"), v)
    return [g.where("Greater", largest, 127, out, v)]


_KEY = ("color", "table", "first")
_HSV = ("saturation", "hue", "value", "key", "shrink")
WRITTEN = {
    "opaque": ((), _opaque),
    "colorkey": (_KEY, _colorkey), "colorhold": (_KEY, _colorhold),
    "lumakey": (("alpha",), _lumakey),
    "hsvkey": (_HSV, _hsvkey), "hsvhold": (_HSV, _hsvhold),
    "despill": (("screen", "mix", "factor", "scales", "brightness", "alpha"), _despill),
    "epx": (("n",), _epx), "xbr": (("n",), _xbr), "hqx": (("n",), _hqx),
    "monochrome": (("near", "level", "mix", "rest", "shrink"), _monochrome),
    "chromanr": (("threshold", "euclidean", "size", "step", "shrink"), _chromanr),
    "yaepblur": (("radius", "sigma"), _yaepblur),
    "edgedetect": (("low", "high", "mix"), _edgedetect),
    "delogo": (("box", "show"), _delogo),
    "maskfun": (("low", "high", "fill", "limit", "chosen"), _maskfun),
    "normalize": (("black", "white", "mix"), _normalize),
    "morpho": (("mode",), _morpho),
    "checkerboard": ((), _checkerboard),
    "anaglyph": (("matrix",), _anaglyph),
    "lut3d": (("interp", "at", "part", "step", "points"), _lut3d),
}
