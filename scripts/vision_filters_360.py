"""ffmpeg's v360 as an ONNX operator: which pixels each pixel of the result is made of depends on the options and the sizes alone, so all of
that is worked out here, in float32 and with the C library's functions as in vf_v360.c, and the model has what comes out of it: a place and two
fractions for each pixel. Tested, not proved."""
import math

import numpy as np

from vision_filters_key import libm

f32, i32 = np.float32, np.int32
RIGHT, LEFT, UP, DOWN, FRONT, BACK = range(6)


def _c(name, *args):
    """A function of the C library, of float32 numbers."""
    f = libm(name, len(args), f32)
    args = np.broadcast_arrays(*(np.asarray(a, dtype=f32) for a in args))
    return np.fromiter(map(f, *(a.ravel().tolist() for a in args)), dtype=f32, count=args[0].size).reshape(args[0].shape)


def _int(x):
    """(int) as x86 does it: the least number for what is too large and for a NaN."""
    ok = np.abs(x) < 2. ** 31
    return np.where(ok, np.where(ok, x, 0), -2. ** 31).astype(np.int64).astype(i32)


def _lrint(x):
    """lrintf, whose lower 32 bits are 0 for a NaN."""
    ok = np.abs(x) < 2. ** 31
    return np.where(ok, np.rint(np.where(ok, x, 0)), 0).astype(np.int64).astype(i32)


def _f(x):
    return np.asarray(x).astype(f32)


def _rescale(x, s):
    return (f32(2) * _f(x) + f32(1)) / _f(s) - f32(1)


def _scale(x, s):
    return (f32(.5) * x + f32(.5)) * (f32(s) - f32(1))


# --- from a pixel of the result to a direction

def _sphere(phi, theta):
    cos = _c("cosf", theta)
    return cos * _c("sinf", phi), _c("sinf", theta), cos * _c("cosf", phi)


def _equirect(i, j, w, h, a):
    return _sphere(_rescale(i, w) * a["range"][0], _rescale(j, h) * a["range"][1])


def _hequirect(i, j, w, h, a):
    return _sphere(*(_f(_rescale(x, s).astype(float) * (math.pi / 2)) for x, s in ((i, w), (j, h))))


def _flat(i, j, w, h, a):
    x, y = a["range"][0] * _rescale(i, w), a["range"][1] * _rescale(j, h)
    return x, y, np.ones_like(x)


def _stereographic(i, j, w, h, a):
    x, y = _rescale(i, w) * a["range"][0], _rescale(j, h) * a["range"][1]
    r = _c("hypotf", x, y)
    theta = _c("atanf", r) * f32(2)
    sin = _c("sinf", theta)
    return x / r * sin, y / r * sin, _c("cosf", theta)


def _fisheye(i, j, w, h, a):
    x, y = a["range"][0] * _rescale(i, w), a["range"][1] * _rescale(j, h)
    phi, theta = _c("atan2f", y, x), _f(math.pi / 2 * (f32(1) - _c("hypotf", x, y)).astype(float))
    cos = _c("cosf", theta)
    return cos * _c("cosf", phi), cos * _c("sinf", phi), _c("sinf", theta)


def _dfisheye(i, j, w, h, a):
    ew = f32(w) * f32(.5)
    right = _f(i) >= ew
    m = np.where(right, f32(1), f32(-1))
    x = a["range"][0] * _rescale(np.where(right, _int(_f(i) - ew), i), ew)
    y = a["range"][1] * _rescale(j, h)
    r = _c("hypotf", x, y)
    lh, theta = np.where(r > 0, r, f32(1)), _f(m.astype(float) * (math.pi / 2) * (f32(1) - r).astype(float))
    cos = _c("cosf", theta)
    return cos * m * x / lh, cos * y / lh, _c("sinf", theta)


def _cylindrical(i, j, w, h, a):
    return _sphere(a["range"][0] * _rescale(i, w), _c("atanf", a["range"][1] * _rescale(j, h)))


def _mercator(i, j, w, h, a):
    phi, y = _f(_rescale(i, w).astype(float) * math.pi + math.pi / 2), _f(_rescale(j, h).astype(float) * math.pi)
    e2 = _c("expf", f32(2) * y)
    div = e2 + f32(1)
    sin = f32(2) * _c("expf", y) / div
    return -sin * _c("cosf", phi), (e2 - f32(1)) / div, sin * _c("sinf", phi)


def _ball(i, j, w, h, a):
    x, y = np.broadcast_arrays(_rescale(i, w), _rescale(j, h))
    r = _c("hypotf", x, y)
    z, lh = f32(2) * r * np.sqrt(f32(1) - r * r), np.where(r > 0, r, f32(1))
    on = r <= 1
    return np.where(on, z * x / lh, f32(0)), np.where(on, z * y / lh, f32(1)), np.where(on, f32(1) - f32(2) * r * r, f32(0))


# --- the six faces of a cube, `across` x `down` of them in a picture

_CUBES = {"c3x2": (3, 2), "c6x1": (6, 1), "c1x6": (1, 6)}


def _pads(fixed, part, w, h, across, down):
    return [f32(1) - f32(fixed) / (f32(n) / f32(k)) if fixed > 0 else f32(1) - f32(part) for n, k in ((w, across), (h, down))]


def _starts(n, k):
    """Where the faces begin in n rows or columns."""
    e = f32(n) / f32(k)
    return np.ceil(e * _f(np.arange(k + 1))).astype(i32), e


def _turn(u, v, rotation):
    """By a quarter for each; rotation: a number for each pixel."""
    r = rotation % 4
    return np.select([r == 0, r == 1, r == 2], [u, -v, -u], v), np.select([r == 0, r == 1, r == 2], [v, u, -v], -u)


def _cube_out(i, j, w, h, a):
    across, down = _CUBES[a["to"]]
    (us, ew), (vs, eh) = _starts(w, across), _starts(h, down)
    pads = _pads(a["fixed"][1], a["part"][1], w, h, across, down)
    i, j = np.broadcast_arrays(i, j)
    col, row = _int(np.floor(_f(i) / ew)), _int(np.floor(_f(j) / eh))
    face = col + across * row
    u, v = _rescale(i - us[col], us[col + 1] - us[col]), _rescale(j - vs[row], vs[row + 1] - vs[row])
    u, v = _turn(u / pads[0], v / pads[1], -np.asarray(a["faces"][1]["turn"])[face])
    d, one = np.asarray(a["faces"][1]["order"])[face], np.ones_like(u)
    return (np.select([d == RIGHT, d == LEFT, d == BACK], [one, -one, -u], u), np.select([d == UP, d == DOWN], [-one, one], v),
            np.select([d == RIGHT, d == LEFT, d == UP, d == DOWN, d == FRONT], [-u, u, v, -v, one], -one))


# for a place beyond the left, right, upper, lower edge of a face: the face that is there, and its u and v as multiples of (u, v)
_NEXT = [[(FRONT, 1, 0, 0, 1), (BACK, 1, 0, 0, 1), (LEFT, 0, 1, -1, 0), (LEFT, 0, -1, 1, 0), (LEFT, 1, 0, 0, 1), (RIGHT, 1, 0, 0, 1)],
         [(BACK, 1, 0, 0, 1), (FRONT, 1, 0, 0, 1), (RIGHT, 0, -1, 1, 0), (RIGHT, 0, 1, -1, 0), (RIGHT, 1, 0, 0, 1), (LEFT, 1, 0, 0, 1)],
         [(UP, 0, 1, -1, 0), (UP, 0, -1, 1, 0), (BACK, -1, 0, 0, -1), (FRONT, 1, 0, 0, 1), (UP, 1, 0, 0, 1), (UP, -1, 0, 0, -1)],
         [(DOWN, 0, -1, 1, 0), (DOWN, 0, 1, -1, 0), (FRONT, 1, 0, 0, 1), (BACK, -1, 0, 0, -1), (DOWN, 1, 0, 0, 1), (DOWN, -1, 0, 0, -1)]]


def _cube_in(vec, w, h, a):
    across, down = _CUBES[a["from"]]
    (us, _), (vs, _) = _starts(w, across), _starts(h, down)
    pads = _pads(a["fixed"][0], a["part"][0], w, h, across, down)
    order, turn = (np.asarray(a["faces"][0][k]) for k in ("order", "turn"))  # order: the face of each direction
    x, y, z = vec
    phi, theta = _c("atan2f", x, z), _c("asinf", y)
    p, q = phi.astype(float), math.pi / 4
    front, left, right = (p >= -q) & (p < q), (p >= -3 * q) & (p < -q), (p >= q) & (p < 3 * q)
    d = np.select([front, left, right], [FRONT, LEFT, RIGHT], BACK)
    p = _f(np.select([front, left, right], [p, p + math.pi / 2, p - math.pi / 2], p + np.where(p > 0, -math.pi, math.pi)))
    limit = _c("atanf", _c("cosf", p))
    d = np.where(theta > limit, DOWN, np.where(theta < -limit, UP, d))
    by = np.select([d <= LEFT, d <= DOWN], [x, y], z)
    u = np.select([d <= LEFT, d == UP], [-z, -x], x) / by
    v = np.select([d == RIGHT, d == LEFT, d <= DOWN, d == FRONT], [y, -y, -z, y], -y) / by
    face = order[d]
    u, v = _turn(u, v, turn[face])
    ew, eh = (us[1:] - us[:-1])[face % across], (vs[1:] - vs[:-1])[face // across]
    u = f32(.5) * _f(ew) * (u * pads[0] + f32(1)) - f32(.5)
    v = f32(.5) * _f(eh) * (v * pads[1] + f32(1)) - f32(.5)
    ui, vi = _int(np.floor(u)), _int(np.floor(v))
    du, dv = u - _f(ui), v - _f(vi)
    nu, nv = np.broadcast_arrays(ui[..., None, None] + np.arange(-1, 3), vi[..., None, None] + np.arange(-1, 3)[:, None])
    ew, eh, d, face = (np.broadcast_to(n[..., None, None], nu.shape) for n in (ew, eh, d, face))
    out = ~((nu >= 0) & (nu < ew) & (nv >= 0) & (nv < eh))
    ru, rv = us[face % across] + nu, vs[face // across] + nv
    if out.any():  # on another face, or in no place that there is
        nu, nv, ew, eh, d, face = (n[out] for n in (nu, nv, ew, eh, d, face))
        u, v = ((f32(2) * _f(n) / _f(e) - f32(1)) / pad for n, e, pad in ((nu, ew, pads[0]), (nv, eh, pads[1])))
        u, v = _turn(u, v, -turn[face])
        beyond = [u < -1, u >= 1, v < -1, v >= 1]
        corner = (beyond[0] | beyond[1]) & (beyond[2] | beyond[3])
        nd, nu, nv = d.copy(), u.copy(), v.copy()
        for side, there in enumerate(beyond):
            there = there & ~corner
            m = np.array(_NEXT[side])[d]
            step = f32(2 - side % 2 * 4)
            pu, pv = (u + step, v) if side < 2 else (u, v + step)
            nd = np.where(there, m[:, 0], nd)
            nu, nv = (np.where(there, _f(m[:, k]) * pu + _f(m[:, k + 1]) * pv, n) for k, n in ((1, nu), (3, nv)))
        face = order[nd]
        nu, nv = _turn(nu, nv, turn[face])
        col, row = face % across, face // across
        ew, eh = us[col + 1] - us[col], vs[row + 1] - vs[row]
        ru[out] = us[col] + np.clip(_lrint(f32(.5) * _f(ew) * (nu * pads[0] + f32(1))), 0, ew - 1)
        rv[out] = vs[row] + np.clip(_lrint(f32(.5) * _f(eh) * (nv * pads[1] + f32(1))), 0, eh - 1)
    return ru, rv, du, dv


# --- from a direction to 4 x 4 pixels of the input, and how far the point is from the second one

def _near(u, v, w, h, seen=None, wide=None):
    """Those around it that are in the picture. seen: elsewhere it is the first pixel."""
    ui, vi = _int(np.floor(u)), _int(np.floor(v))
    du, dv = u - _f(ui), v - _f(vi)
    with np.errstate(over="ignore"):
        us = np.clip(ui[..., None, None] + np.arange(-1, 3, dtype=i32), 0, (w if wide is None else wide) - 1)
        vs = np.clip(vi[..., None, None] + np.arange(-1, 3, dtype=i32)[:, None], 0, h - 1)
    us, vs = np.broadcast_arrays(us, vs)
    if seen is not None:
        us, vs = (np.where(seen[..., None, None], n, 0) for n in (us, vs))
    return us, vs, du, dv


def _in(u, v, w, h):
    ui, vi = _int(np.floor(u)), _int(np.floor(v))
    return (vi >= 0) & (vi < h) & (ui >= 0) & (ui < w)


def _to_equirect(vec, w, h, a):
    u, v = _scale(_c("atan2f", vec[0], vec[2]) / a["inner"][0], w), _scale(_c("asinf", vec[1]) / a["inner"][1], h)
    ui, vi = _int(np.floor(u)), _int(np.floor(v))
    with np.errstate(over="ignore"):
        us = ui[..., None, None] + np.arange(-1, 3, dtype=i32)
        vs = vi[..., None, None] + np.arange(-1, 3, dtype=i32)[:, None]
        us, vs = np.broadcast_arrays(us, vs)
        us = np.where((vs < 0) | (vs >= h), us + i32(w // 2), us) % w  # over a pole
        vs = np.clip(np.where(vs < 0, -vs, np.where(vs >= h, 2 * h - 1 - vs, vs)), 0, h - 1)
    return us, vs, u - _f(ui), v - _f(vi)


def _to_hequirect(vec, w, h, a):
    phi, theta = (_f(p.astype(float) / (math.pi / 2)) for p in (_c("atan2f", vec[0], vec[2]), _c("asinf", vec[1])))
    return _near(_scale(phi, w), _scale(theta, h), w, h)


def _to_flat(vec, w, h, a):
    r = _c("tanf", _c("acosf", vec[2]))
    r = np.where(np.abs(r) < f32(1e+6), r, _c("hypotf", w, h))
    far = _c("hypotf", vec[0], vec[1])
    c = np.where(far <= f32(1e-6), f32(1), r / far)
    before = vec[2] >= 0
    u, v = (np.where(before, _scale(p * c / k, n), f32(0)) for p, k, n in ((vec[0], a["inner"][0], w), (vec[1], a["inner"][1], h)))
    return _near(u, v, w, h, _in(u, v, w, h) & before)


def _to_stereographic(vec, w, h, a):
    r = _c("tanf", _c("acosf", vec[2]) * f32(.5))
    c = r / _c("hypotf", vec[0], vec[1])
    x, y = vec[0] * c / a["inner"][0], vec[1] * c / a["inner"][1]
    u, v = _scale(x, w), _scale(y, h)
    seen = np.isfinite(x) & np.isfinite(y) & _in(u, v, w, h)
    us, vs, du, dv = _near(u, v, w, h, seen)
    return us, vs, np.where(seen, du, f32(0)), np.where(seen, dv, f32(0))


def _to_fisheye(vec, w, h, a):
    r = _c("hypotf", vec[0], vec[1])
    lh, phi = np.where(r > 0, r, f32(1)), _f(_c("atan2f", r, vec[2]).astype(float) / math.pi)
    u, v = (p / lh * phi / k for p, k in zip(vec, a["inner"]))
    seen = (np.abs(u) < f32(.5)) & (np.abs(v) < f32(.5))
    us, vs, du, dv = _near(_scale(u * f32(2), w), _scale(v * f32(2), h), w, h, seen)
    return us, vs, np.where(seen, du, f32(0)), np.where(seen, dv, f32(0))


def _to_dfisheye(vec, w, h, a):
    ew, r = f32(w) * f32(.5), _c("hypotf", vec[0], vec[1])
    lh, theta = np.where(r > 0, r, f32(1)), _f(_c("acosf", np.abs(vec[2])).astype(float) / math.pi)
    u, v = (_scale(theta * (p / lh) / k, n) for p, k, n in zip(vec, a["inner"], (ew, h)))
    before = vec[2] >= 0
    us, vs, du, dv = _near(np.where(before, u, ew - u - f32(1)), v, w, h, wide=int(ew - f32(1)) + 1)
    return us + np.where(before, int(np.ceil(ew)), 0)[..., None, None], vs, du, dv


def _to_cylindrical(vec, w, h, a):
    theta = _c("asinf", vec[1])
    u, v = _scale(_c("atan2f", vec[0], vec[2]) / a["inner"][0], w), _scale(_c("tanf", theta) / a["inner"][1], h)
    most = math.pi * float(f32(a["high"])) / 180
    return _near(u, v, w, h, _in(u, v, w, h) & (np.abs(theta.astype(float)) <= most))


def _to_mercator(vec, w, h, a):
    theta = _c("logf", (f32(1) + vec[1]) / (f32(1) - vec[1])).astype(float) / (2 * math.pi)
    return _near(_scale(_f(_c("atan2f", vec[0], vec[2]).astype(float) / math.pi), w), _scale(np.clip(_f(theta), f32(-1), f32(1)), h), w, h)


def _to_ball(vec, w, h, a):
    r, l = _f(np.sqrt(f32(1) - vec[2]).astype(float) / math.sqrt(2)), _c("hypotf", vec[0], vec[1])
    d = np.where(l > 0, l, f32(1))
    return _near(_scale(r * vec[0] / d, w), _scale(r * vec[1] / d, h), w, h)


OUT = {"e": _equirect, "he": _hequirect, "flat": _flat, "sg": _stereographic, "fisheye": _fisheye, "dfisheye": _dfisheye, "cylindrical": _cylindrical,
       "mercator": _mercator, "ball": _ball} | dict.fromkeys(_CUBES, _cube_out)
IN = {"e": _to_equirect, "he": _to_hequirect, "flat": _to_flat, "sg": _to_stereographic, "fisheye": _to_fisheye, "dfisheye": _to_dfisheye,
      "cylindrical": _to_cylindrical, "mercator": _to_mercator, "ball": _to_ball} | dict.fromkeys(_CUBES, _cube_in)


def _times(a, b):
    """Of quaternions."""
    return (a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3], a[1] * b[0] + a[0] * b[1] + a[2] * b[3] - a[3] * b[2],
            a[2] * b[0] + a[0] * b[2] + a[3] * b[1] - a[1] * b[3], a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1])


def _rotation(angles, order):
    half = [f32(float(f32(v)) * math.pi / 180) * f32(.5) for v in angles]
    (sy, sp, sr), (cy, cp, cr) = (_c(n, half) for n in ("sinf", "cosf"))
    o = f32(0)
    turns = {"y": (cy, o, sy, o), "p": (cp, sp, o, o), "r": (cr, o, o, sr)}
    q = (f32(1), o, o, o)
    for k in order:
        q = _times(q, turns[k])
    return q


def _normal(vec):
    n = np.sqrt(vec[0] * vec[0] + vec[1] * vec[1] + vec[2] * vec[2])
    return [p / n for p in vec]


def places(rows, w, h, iw, ih, a):
    """For the rows of a result w x h, from an input iw x ih: (us, vs, du, dv), 4 x 4 columns and rows for each pixel, and the fractions."""
    i, j = np.meshgrid(np.arange(w, dtype=i32), np.asarray(rows, dtype=i32))
    with np.errstate(all="ignore"):
        vec = OUT[a["to"]](*((j, i, h, w) if a["transpose"][1] else (i, j, w, h)), a)
        vec = _normal((vec[0] + f32(a["shift"][0]), vec[1] + f32(a["shift"][1]), vec[2]))
        q = _rotation(a["angles"], a["turns"])
        vec = _normal(_times(_times(q, (f32(0), *vec)), (q[0], -q[1], -q[2], -q[3]))[1:])
        vec = [p * f32(-1 if m else 1) for p, m in zip(vec, a["flip"])]
        if a["transpose"][0]:
            vs, us, du, dv = IN[a["from"]](vec, ih, iw, a)
        else:
            us, vs, du, dv = IN[a["from"]](vec, iw, ih, a)
    if a["back"][0]:
        us = iw - 1 - us
    if a["back"][1]:
        vs = ih - 1 - vs
    return us, vs, du, dv


# --- the kernels: how much the pixels in the 2, 3 or 4 columns (or rows) count, by the fraction t

def _cubic(t):
    tt = t * t
    ttt = tt * t
    six, three, two = f32(6), f32(3), f32(2)
    return [t * f32(-1) / three + tt / two - ttt / six, 1 - t / two - tt + ttt / two, t + tt / two - ttt / two, t * f32(-1) / six + ttt / six]


def _lagrange(t):
    return [(t - 1) * (t - 2) * f32(.5), t * f32(-1) * (t - 2), t * (t - 1) * f32(.5)]


def _spline16(t):
    def n(a, b=1):
        return f32(a) / f32(b)
    return [((t * (n(-1) / n(3)) + n(.8)) * t - n(7, 15)) * t, ((t - n(9, 5)) * t - n(.2)) * t + 1, ((n(6, 5) - t) * t + n(.8)) * t,
            ((t * n(1, 3) - n(.2)) * t - n(2, 15)) * t]


KERNELS = {"near": (1, None), "line": (2, lambda t: [1 - t, t]), "lagrange9": (3, _lagrange), "cube": (4, _cubic), "sp16": (4, _spline16)}
_FIRST = {1: 1, 2: 1, 3: 1, 4: 0}


def _v360(g, planes, a):
    """Each pixel's place is that of its first pixel. Where its pixels are no block of the picture, as at the edges, a block of them is put below the picture."""
    v, (w, h), (n, kernel) = planes[0], a["size"], KERNELS[a["interp"]]
    a = dict(a, **{k: [f32(x) for x in a[k]] for k in ("range", "inner")}, faces=[{"order": a[k][:6], "turn": a[k][6:]} for k in ("into", "outof")])
    first = _FIRST[n]
    at, fu, fv, blocks = np.empty((h, w), i32), np.zeros((h, w), f32), np.zeros((h, w), f32), {}
    if n > 1 and v.w < n:
        raise ValueError(f"v360: {v.w} columns")
    for top in range(0, h, 64):
        rows = np.arange(top, min(top + 64, h))
        us, vs, du, dv = places(rows, w, h, v.w, v.h, a)
        if n == 1:
            y, x = _lrint(dv) + 1, _lrint(du) + 1
            pick = np.arange(len(rows))[:, None], np.arange(w), y, x
            at[rows] = vs[pick] * v.w + us[pick]
            continue
        us, vs = (k[..., first:first + n, first:first + n] for k in (us, vs))
        flat = vs * v.w + us
        whole = (us == us[..., :1, :1] + np.arange(n)).all((2, 3)) & (vs == vs[..., :1, :1] + np.arange(n)[:, None]).all((2, 3))
        none = np.isnan(du) | np.isnan(dv)  # no weight at all: ffmpeg's result is 0
        flat, whole = np.where(none[..., None, None], -1, flat), whole & ~none
        at[rows], fu[rows], fv[rows] = flat[..., 0, 0], np.where(none, 0, du), np.where(none, 0, dv)
        if not whole.all():
            for y, x in zip(*np.nonzero(~whole)):
                at[top + y, x] = -1 - blocks.setdefault(flat[y, x].tobytes(), len(blocks))
    if blocks:
        per, dtype = v.w // n, us.dtype if n == 1 else flat.dtype
        below = np.zeros((-(-len(blocks) // per) * n, v.w), dtype)
        for i, b in enumerate(blocks):
            y, x = i // per * n, i % per * n
            below[y:y + n, x:x + n] = np.frombuffer(b, dtype).reshape(n, n)
        i = -1 - at
        at = np.where(at < 0, (v.h + i // per * n) * v.w + i % per * n, at)
        extra = g.taken(v, g.plane(np.maximum(below, 0)))
        if (below < 0).any():
            extra = g.where("Equal", g.plane((below < 0).astype(int)), 1, 0, extra)
        v = g.stack(v, extra)
    at = g.plane(at)
    if n == 1:
        return [g.taken(v, at)]
    cols, rows = kernel(g.real_plane(fu)), kernel(g.real_plane(fv))
    total = None
    for y in range(n):
        for x in range(n):
            t = g.mul(g.taken(v, g.add(at, y * v.w + x)), (cols[x] * rows[y] * f32(16385)).round())
            total = t if total is None else g.add(total, t)
    return [g.clamp(g.shr(total, 14))]


WRITTEN = {"v360": (("from", "to", "interp", "size", "range", "inner", "high", "angles", "turns", "shift", "flip", "back", "transpose", "into", "outof", "fixed", "part"), _v360)}
