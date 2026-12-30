"""Filters of two videos whose frames are not at the same numbers: `xfade`, and the choice that `concat` and `freezeframes` make.

Their inputs are the planes of a frame of the first video, the same planes of one of the second, and the number of the frame as
four bytes, the least first. scripts/vision_run.py says which frames those are (see the model's property `window`, sync=).
The transitions are what libavfilter 6.1.1 (vf_xfade.c) computes for 8 bits, in float32 and in the order of its operations.
"""
import ctypes
import ctypes.util
import math

import numpy as np

_libm = ctypes.CDLL(ctypes.util.find_library("m") or "libm.so.6")
F = np.float32


def _libm_f(name, *args):
    """A function of float32 in the C library, on arrays: numpy's own may round otherwise."""
    f = getattr(_libm, name)
    f.restype, f.argtypes = ctypes.c_float, [ctypes.c_float] * len(args)
    return np.vectorize(lambda *v: f(*v), otypes=[np.float32])(*args)


def _number(g, number):
    """The number of the frame, as an image of one pixel."""
    n = None
    for i in range(4):
        byte = g.mul(g.long(g.pick(number, 3, [i])), 1 << 8 * i)
        n = byte if n is None else g.add(n, byte)
    return g.short(g.clamp(n, 0, 2 ** 31 - 1))


def _spread(g, v, size):
    """An image of one pixel as one of this size."""
    return g.pick(g.pick(v, 2, [0] * size[0]), 3, [0] * size[1])


def _either(g, planes, a):
    """The planes of the second video where the number is not 0, else those of the first."""
    half = (len(planes) - 1) // 2
    flag = _number(g, planes[-1])
    return [g.where("Greater", _spread(g, flag, v.size), 0, w, v) for v, w in zip(planes[:half], planes[half:-1])]


# Those that take pixels of one place from either frame or the background: the frames' own numbers, at other places
REFUSED = {"custom": "an expression"}
WIPES = ("wipeleft", "wiperight", "wipeup", "wipedown", "wipetl", "wipetr", "wipebl", "wipebr")
MOVES = tuple(f"{k}{d}" for k in ("slide", "cover", "reveal") for d in ("left", "right", "up", "down"))
SMOOTH = ("smoothleft", "smoothright", "smoothup", "smoothdown", "vertopen", "vertclose", "horzopen", "horzclose",
          "diagtl", "diagtr", "diagbl", "diagbr", "circleopen", "circleclose", "radial")
SLICES = ("hlslice", "hrslice", "vuslice", "vdslice")
WINDS = ("hlwind", "hrwind", "vuwind", "vdwind")
OTHERS = ("fade", "fadeblack", "fadewhite", "fadegrays", "distance", "dissolve", "pixelize", "circlecrop", "rectcrop", "squeezeh", "squeezev",
          "hblur", "zoomin", "fadefast", "fadeslow")
TRANSITIONS = (*WIPES, *MOVES, *SMOOTH, *SLICES, *WINDS, *OTHERS)


def reads_outside(name, progress, size):
    """Whether vf_xfade.c reads past a frame's row or last row at this progress: at 1, a move whose distance is the whole size."""
    h, w = size
    if name not in ("slideleft", "slideup", "revealleft", "revealup"):
        return False
    n = w if name.endswith("left") else h
    return any(int(F(-p) * F(n)) == -n for p in progress)


class _Frames:
    """The frames of the transition: progress[k], and which of them a run is."""

    def __init__(self, g, size, progress, k):
        self.g, self.h, self.w, self.p, self.k = g, *size, np.asarray(progress, dtype=F), k

    def scalar(self, values):
        """An image with the value of this frame: a whole number, or float32."""
        values = np.asarray(values)
        if values.dtype.kind == "f":
            return _spread(self.g, self.g.real_table(values, self.k, values.dtype.type), (self.h, self.w))
        return _spread(self.g, self.g.table(values.astype(np.int32), self.k), (self.h, self.w))

    def along(self, values, axis):
        """values[frame, place]: an image whose rows (axis 2) or columns (3) have this frame's value of each."""
        values = np.asarray(values)
        n = values.shape[1]
        g = self.g
        place = g.rows(np.arange(self.h), self.w) if axis == 2 else g.cols(np.arange(self.w), self.h)
        assert n == (self.h if axis == 2 else self.w)
        at = g.add(g.mul(_spread(g, self.k, (self.h, self.w)), n), place)
        return g.table(values.ravel().astype(np.int32), at)


def _smoothstep(t):
    t = t.clip(0, 1)
    return t * t * (3.0 - t * 2.0)


def _mix(a, b, m):
    """a * m + b * (1.f - m)"""
    return a * m + b * (1.0 - m)


def _edge(e0, e1, x):
    """smoothstep(e0, e1, x) of float32, on numbers."""
    t = np.clip((x - F(e0)) / (F(e1) - F(e0)), F(0), F(1))
    return t * t * (F(3) - F(2) * t)


def _position(name, h, w):
    """For the transitions that mix the two frames by smoothstep(0, 1, pos - f(progress)): (pos, f, whether A is mixed in first)."""
    y, x = np.mgrid[0:h, 0:w]
    xf, yf, wf, hf, one, two = x.astype(F), y.astype(F), F(w), F(h), F(1), F(2)
    twice = lambda p: p * two
    if name == "smoothleft":
        return one + xf / wf, twice, False
    if name == "smoothright":
        return one + (wf - one - xf) / wf, twice, False
    if name == "smoothup":
        return one + yf / hf, twice, False
    if name == "smoothdown":
        return one + (hf - one - yf) / hf, twice, False
    w2, h2 = F(w // 2), F(h // 2)
    if name in ("vertopen", "vertclose", "horzopen", "horzclose"):
        half, v = (w2, xf) if name.startswith("vert") else (h2, yf)
        if half == 0:
            raise ValueError(f"xfade: {name} of a frame one pixel across")
        d = np.abs((v - half) / half)
        return two - d if name.endswith("open") else one + d, twice, False
    if name.startswith("diag"):
        xx = xf / wf if name.endswith("l") else (wf - one - xf) / wf
        yy = yf if name[4] == "t" else hf - one - yf
        return one + xx * yy / hf, twice, False
    if name in ("circleopen", "circleclose"):
        z = _libm_f("hypotf", F(w // 2), F(h // 2))
        pos = _libm_f("hypotf", (x - w // 2).astype(F), (y - h // 2).astype(F)) / z
        if name == "circleopen":
            return pos, lambda p: -((p - F(.5)) * F(3)), True
        return pos, lambda p: -((one - p - F(.5)) * F(3)), False
    raise ValueError(name)


def _xfade(g, planes, a):
    """transition of the frames `first` to `last`, of the first video before them and of the second behind them. progress: that
    of each of these frames; rgb: whether the planes are G B R (A), else Y U V (A)."""
    half = (len(planes) - 1) // 2
    va, vb = planes[:half], planes[half:-1]
    name, first, last = a["transition"], a["first"], a["last"]
    n = _number(g, planes[-1])
    size = va[0].size
    assert all(v.size == size for v in (*va, *vb))
    k = g.clamp(g.add(n, -first), 0, last - first)
    t = _Frames(g, size, a["progress"], k)
    made = _transition(g, t, name, va, vb, a["rgb"])
    now = _spread(g, n, size)
    return [g.where("Greater", now, last, w, g.where("Greater", now, first - 1, m, v)) for v, w, m in zip(va, vb, made)]


def _transition(g, t, name, va, vb, rgb):
    h, w, p = t.h, t.w, t.p
    count = len(va)
    one, two = F(1), F(2)
    black = [0, 0, 0, 255] if rgb else [0, 127, 127, 255]
    white = [255] * 4 if rgb else [255, 127, 127, 255]
    x, y = g.cols(np.arange(w), h), g.rows(np.arange(h), w)
    mask = lambda cond, i, j: [g.where("Greater", cond, 0, b, v) for v, b in zip(i, j)]  # j where cond > 0, else i
    mixed = lambda m: [_mix(g.real(a), g.real(b), m).byte() for a, b in zip(va, vb)]
    if name == "fade":
        return mixed(t.scalar(p))
    if name in WIPES:
        wa, ha = (p * F(w)).astype(np.int64), (p * F(h)).astype(np.int64)
        wb, hb = (F(w) * (one - p)).astype(np.int64), (F(h) * (one - p)).astype(np.int64)
        over = lambda v, z: g.where("Greater", v, t.scalar(z), 1, 0)  # v > z
        upto = lambda v, z: g.add(g.mul(over(v, z), -1), 1)
        both = lambda i, j: g.mul(i, j)
        if name == "wipeleft":
            return mask(over(x, wa), va, vb)
        if name == "wiperight":
            return mask(over(x, wb), vb, va)
        if name == "wipeup":
            return mask(over(y, ha), va, vb)
        if name == "wipedown":
            return mask(over(y, hb), vb, va)
        if name == "wipetl":
            return mask(both(upto(y, ha), upto(x, wa)), vb, va)
        if name == "wipetr":
            return mask(both(upto(y, ha), over(x, wb)), vb, va)
        if name == "wipebl":
            return mask(both(over(y, hb), upto(x, wa)), vb, va)
        return mask(both(over(y, hb), over(x, wb)), vb, va)
    if name in MOVES:
        down = name.endswith(("up", "down"))
        n, axis = (h, 2) if down else (w, 3)
        sign = -one if name.endswith(("left", "up")) else one
        z = np.asarray([int(F(sign * v) * F(n)) for v in p], dtype=np.int64)
        moved = z[:, None] + np.arange(n)[None]
        inside = ((moved >= 0) & (moved < n)).astype(np.int64)
        # C's %: the sign of the dividend
        zz = np.fmod(moved, n) + n * (moved < 0)
        zz = np.clip(zz, 0, n - 1)  # past the end only where reads_outside() refuses
        inside, at = t.along(inside, axis), t.along(zz, axis)
        other = y if not down else x
        moved_of = lambda v: g.at(v, other, at) if not down else g.at(v, at, other)
        if name.startswith("slide"):
            return mask(inside, [moved_of(v) for v in va], [moved_of(v) for v in vb])
        if name.startswith("cover"):
            return mask(inside, va, [moved_of(v) for v in vb])
        return mask(inside, [moved_of(v) for v in va], vb)
    if name in SMOOTH:
        if name == "radial":
            yy, xx = np.mgrid[0:h, 0:w]
            angle = _libm_f("atan2f", (xx - w // 2).astype(F), (yy - h // 2).astype(F)).astype(np.float64)
            turn = (p - F(.5)).astype(np.float64) * (math.pi * 2.5)
            s = (g.real_plane(angle) - t.scalar(turn)).to(F)
            a_first = False
        else:
            pos, f, a_first = _position(name, h, w)
            s = g.real_plane(pos) - t.scalar(np.asarray(f(p), dtype=F))
        m = _smoothstep(s)
        u, v = (va, vb) if a_first else (vb, va)
        return [_mix(g.real(i), g.real(j), m).byte() for i, j in zip(u, v)]
    if name in SLICES:
        down = name[0] == "v"
        n = h if down else w
        v = np.arange(n).astype(F)
        u = v / F(n)
        if name in ("hrslice", "vdslice"):
            u = (F(n) - one - v) / F(n)
            tenth = F(10) * u
        else:
            tenth = F(10) * v / F(n)
        frac = tenth - np.floor(tenth)
        smooth = _edge(-.5, 0, u[None] - (p * F(1.5))[:, None])
        pick = (smooth > frac[None]).astype(np.int64)  # ss = smooth <= frac ? 0 : 1; then mix(xf1, xf0, ss)
        return mask(t.along(pick, 2 if down else 3), va, vb)
    if name in WINDS:
        down = name[0] == "v"
        n, across = (h, w) if down else (w, h)
        v = np.arange(n).astype(F) / F(n)
        if name in ("hlwind", "vuwind"):
            v = one - v
        along = v * (one - F(.2))
        i = np.arange(across).astype(F)
        value = _libm_f("sinf", i * F(12.9898) + F(0) * F(78.233)) if down else _libm_f("sinf", F(0) * F(12.9898) + i * F(78.233))
        r = value * F(43758.545)
        r = r - np.floor(r)
        # fx * (1.f - 0.2f) + 0.2f * r
        pos = along[:, None] + F(.2) * r[None] if down else along[None] + F(.2) * r[:, None]
        q = (one - p) * (one + F(.2))
        s = (g.real_plane(pos) - t.scalar(q)) / float(F(-.2) - F(0))
        m = _smoothstep(s)
        return [_mix(g.real(b), g.real(a), m).byte() for a, b in zip(va, vb)]
    if name in ("fadeblack", "fadewhite"):
        bg = black if name == "fadeblack" else white
        phase = F(.2)
        s1, s2 = t.scalar(_edge(one - phase, one, p)), t.scalar(_edge(phase, one, p))
        m = t.scalar(p)
        flat = lambda v: t.scalar(np.full(len(p), v, dtype=F))
        return [_mix(_mix(g.real(a), flat(bg[i]), s1), _mix(flat(bg[i]), g.real(b), s2), m).byte() for i, (a, b) in enumerate(zip(va, vb))]
    if name == "fadegrays":
        def grey(v):
            if rgb:
                total = g.div(g.add(g.add(v[0], v[1]), v[2]), 3)
                return [total, total, total, *v[3:]]
            mid = lambda: g.flat(h, w, 128)
            return [v[0], *(mid() for _ in v[1:3]), *v[3:]]
        ga, gb = grey(va), grey(vb)
        phase = F(.2)
        s1, s2 = t.scalar(_edge(one - phase, one, p)), t.scalar(_edge(phase, one, p))
        m = t.scalar(p)
        return [_mix(_mix(g.real(a), g.real(i), s1), _mix(g.real(j), g.real(b), s2), m).byte() for a, b, i, j in zip(va, vb, ga, gb)]
    if name == "distance":
        total = None
        for a, b in zip(va, vb):
            d = g.real(a) / 255.0 - g.real(b) / 255.0
            total = d.square() if total is None else total + d.square()
        near = g.real(g.above(total.sqrt(), t.scalar(p), g.flat(h, w, 0), g.flat(h, w, 1)))  # sqrtf(dist) <= progress
        m = t.scalar(p)
        return [_mix(_mix(g.real(a), g.real(b), near), g.real(b), m).byte() for a, b in zip(va, vb)]
    if name == "dissolve":
        yy, xx = np.mgrid[0:h, 0:w]
        r = _libm_f("sinf", xx.astype(F) * F(12.9898) + yy.astype(F) * F(78.233)) * F(43758.545)
        r = r - np.floor(r)
        s = g.real_plane(r * two) + t.scalar(p * two) - 1.5
        return [g.above(s, float(np.nextafter(F(.5), F(0))), a, b) for a, b in zip(va, vb)]
    if name == "pixelize":
        d = np.minimum(p, one - p)
        dist = np.ceil(d * F(50)) / F(50)
        sq = two * dist * F(min(w, h)) / F(20)

        def places(n):
            v = np.arange(n).astype(F)
            out = []
            for k, s in zip(dist, sq):
                out.append(np.minimum((np.floor(v / s) + F(.5)) * s, F(n - 1)).astype(np.int64) if k > 0 else np.arange(n))
            return np.stack(out)
        sx, sy = t.along(places(w), 3), t.along(places(h), 2)
        m = t.scalar(p)
        return [_mix(g.real(g.at(a, sy, sx)), g.real(g.at(b, sy, sx)), m).byte() for a, b in zip(va, vb)]
    if name == "circlecrop":
        z = _libm_f("powf", two * np.abs(p - F(.5)), np.full(len(p), 3, dtype=F)) * _libm_f("hypotf", F(w // 2), F(h // 2))
        yy, xx = np.mgrid[0:h, 0:w]
        dist = g.real_plane(_libm_f("hypotf", (xx - w // 2).astype(F), (yy - h // 2).astype(F)))
        half = t.scalar((p < F(.5)).astype(np.int64))
        outside = g.above(dist, t.scalar(z), g.flat(h, w, 1), g.flat(h, w, 0))
        out = []
        for i, (a, b) in enumerate(zip(va, vb)):
            out.append(g.where("Greater", outside, 0, black[i], g.where("Greater", half, 0, b, a)))
        return out
    if name == "rectcrop":
        zh = (np.abs(p - F(.5)) * F(h)).astype(np.int64)
        zw = (np.abs(p - F(.5)) * F(w)).astype(np.int64)
        columns = t.along((np.abs(np.arange(w) - w // 2)[None] < zw[:, None]).astype(np.int64), 3)
        rows = t.along((np.abs(np.arange(h) - h // 2)[None] < zh[:, None]).astype(np.int64), 2)
        inside = g.mul(rows, columns)
        half = t.scalar((p < F(.5)).astype(np.int64))
        return [g.where("Greater", inside, 0, g.where("Greater", half, 0, b, a), black[i]) for i, (a, b) in enumerate(zip(va, vb))]
    if name == "hblur":
        # the mean of the pixels from a place to `size` behind it, as far as there are; the float32 sums of bytes are exact
        prog = np.where(p <= F(.5), p * two, (one - p) * two)
        size = (one + F(w // 2) * prog).astype(np.int64)
        places = np.arange(w)[None]
        last = t.along(np.minimum(places + size[:, None], w) - 1, 3)
        count = g.real(t.along(np.minimum(size[:, None], w - places), 3))
        before = g.cols(np.maximum(np.arange(w) - 1, 0), h)

        def blurred(v):
            sums = g.cumsum(v, 3)
            left = g.mul(g.at(sums, y, before), g.cols([int(c > 0) for c in range(w)], h))
            total = g.sub(g.at(sums, y, last), left)
            total.lo = max(total.lo, 0)
            return g.real(total) / count
        m = t.scalar(p)
        return [_mix(blurred(a), blurred(b), m).byte() for a, b in zip(va, vb)]
    if name == "zoomin":
        zf = _edge(.5, 1, p)[:, None]

        def places(n):
            u = np.arange(n).astype(F) / F(n)
            u = F(.5) + (u[None] - F(.5)) * zf
            return np.clip(np.ceil(u * F(n - 1)), 0, n - 1).astype(np.int64)
        sx, sy = t.along(places(w), 3), t.along(places(h), 2)
        m = t.scalar(_edge(0, .5, p))
        return [_mix(g.real(g.at(a, sy, sx)), g.real(b), m).byte() for a, b in zip(va, vb)]
    if name in ("fadefast", "fadeslow"):
        # progress to a power that the difference of the two pixels gives
        d = np.arange(256).astype(F) * (one / F(255))
        power = one + _libm_f("logf", one + d if name == "fadefast" else two - d)
        weights = _libm_f("powf", p[:, None], power[None]).ravel()
        base = g.mul(_spread(g, t.k, (h, w)), 256)
        out = []
        for a, b in zip(va, vb):
            far = g.sub(a, b)
            m = g.real_table(weights, g.add(base, g.clamp(g.max(far, g.mul(far, -1)))))
            out.append(_mix(g.real(a), g.real(b), m).byte())
        return out
    assert name in ("squeezeh", "squeezev"), name
    down = name == "squeezeh"
    n = h if down else w
    v = np.arange(n).astype(F)
    inside, at = np.zeros((len(p), n), np.int64), np.zeros((len(p), n), np.int64)
    for k, q in enumerate(p):
        with np.errstate(divide="ignore", invalid="ignore"):
            z = F(.5) + (v / F(n) - F(.5)) / q
        out = (z < 0) | (z > 1)
        inside[k] = ~out
        # at progress 0 the middle is 0 / 0, which is not outside, and lrintf of it is made 0 by (int)
        at[k] = np.where(np.isfinite(z), np.clip(np.rint(np.where(np.isfinite(z), z, 0) * F(n - 1)), 0, n - 1), 0).astype(np.int64)
    inside, at = t.along(inside, 2 if down else 3), t.along(at, 2 if down else 3)
    moved = [g.at(a, at, x) if down else g.at(a, y, at) for a in va]
    return mask(inside, vb, moved)


WRITTEN = {
    "either": ((), _either),
    "xfade": (("transition", "first", "last", "progress", "rgb"), _xfade),
}
