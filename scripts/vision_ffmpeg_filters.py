"""The filters of an ffmpeg graph that are operators of scripts/vision_filters.py: their options, and the numbers they come to.

FILTERS is name -> (pixel formats, order of the options, f(frames, options) -> frame or frames). A frame is vision_ffmpeg.Frame.
In a format that is not named ffmpeg would convert the frames first, so there the filter is refused. All from the source of
libavfilter 6.1.1.
"""
import math
import re

import numpy as np

import vision_filters
from vision_ffmpeg_text import Expression, colour, number, options, switch

P4 = ("yuv420p", "yuv422p", "yuv444p", "yuv440p")
PLANAR, RGBS = ("gray", "gbrp", *P4), ("gbrp", "rgb24", "bgr24")
ALL = (*PLANAR, "rgb24", "bgr24")
f32 = np.float32


def pads(name, args):
    """How many inputs and outputs a filter has."""
    if name in ("split", "hstack", "vstack", "xstack"):
        o = options(name, args, ["outputs"] if name == "split" else FILTERS[name][1])
        n = int(number(o.get("outputs", o.get("inputs", "2"))))
        if "grid" in o:
            n = math.prod(_grid(o["grid"]))
        return (1, n) if name == "split" else (n, 1)
    if name == "mergeplanes":
        o = options(name, args, FILTERS[name][1])
        return max(s for s, _ in _mapping(o)) + 1, 1
    if name == "extractplanes":
        return 1, len(options(name, args, ["planes"]).get("planes", "r").split("+"))
    return {"blend": 2, "lut2": 2, "overlay": 2, "maskedthreshold": 2, "maskedmin": 3, "maskedmax": 3, "maskedmerge": 3, "threshold": 4}.get(name, 1), 1


def evaluate(name, text, env, never=()):
    """An expression's value. never: variables that change from frame to frame."""
    e = Expression(text, (*env, *never))
    if e.used & set(never):
        raise ValueError(f"{name}: '{text}' depends on the time")
    return e(env)


def whole(v, what):
    """(int) of a double."""
    if not (math.isfinite(v) and abs(v) < 2 ** 31):
        raise ValueError(f"{what} is {v}")
    return int(v)


def lrint(v, what):
    whole(v, what)
    return round(v)


def _int(o, key, default, lo, hi):
    v = number(o.get(key, str(default)))
    if not lo <= v <= hi:
        raise ValueError(f"{key} is {v:g}, not from {lo} to {hi}")
    return round(v)


def _float(o, key, default, lo, hi):
    v = number(o.get(key, str(default)))
    if not lo <= v <= hi:
        raise ValueError(f"{key} is {v:g}, not from {lo} to {hi}")
    return v


def _choice(o, key, default, names):
    """One of names, a dict of what may be written to what it is."""
    v = o.get(key, default)
    if v not in names:
        raise ValueError(f"{key}={v} is not supported (there are {', '.join(names)})")
    return names[v]


def _planes(o, f):
    bits = _int(o, "planes", 15, 0, 15)
    return [p for p in range(len(f.sub)) if bits >> p & 1]


def _alike(fs, size=True):
    a = fs[0]
    for b in fs[1:]:
        if b.fmt != a.fmt:
            raise ValueError(f"the inputs are {a.fmt} and {b.fmt}")
        if size and (a.w, a.h) != (b.w, b.h):
            raise ValueError(f"the inputs are {a.w}x{a.h} and {b.w}x{b.h}")


def _is(values, f, p):
    """A table on a plane, unless it changes nothing."""
    t = [int(v) for v in values]
    if t != list(range(256)):
        f.lines[p].append("table " + " ".join(map(str, t)))


def _rgb(f):
    """The planes of R, G and B."""
    return [f.comps.index(c) for c in "rgb"]


def fill(f, rgba):
    """What drawutils makes of a colour, for each plane."""
    r, g, b = (v / 255 for v in rgba[:3])
    if f.fmt in RGBS:
        return [dict(zip("rgb", rgba))[c] for c in f.comps]
    kr, kg, kb = .299, .587, .114
    y = kr * r + kg * g + kb * b
    yuv = y * 219 / 255 + 16 / 255, (b - y) / (2 * (1 - kb)) * 224 / 255 + 128 / 255, (r - y) / (2 * (1 - kr)) * 224 / 255 + 128 / 255
    return [int(v * 255 + .5) for v in yuv[:len(f.sub)]]


# --- tables

def _eq(f, o):
    never = ("n", "r", "t", "pos")
    v = {k: float(f32(min(max(f32(evaluate("eq", o.get(k, d), {}, never)), lo), hi))) for k, d, lo, hi in (
        ("contrast", "1.0", -1000, 1000), ("brightness", "0.0", -1, 1), ("saturation", "1.0", 0, 3), ("gamma", "1.0", .1, 10),
        ("gamma_r", "1.0", .1, 10), ("gamma_g", "1.0", .1, 10), ("gamma_b", "1.0", .1, 10), ("gamma_weight", "1.0", 0, 1))}
    if o.get("eval", "init") not in ("init", "0"):
        raise ValueError("eval=frame")
    params = [(v["contrast"], v["brightness"], v["gamma"] * v["gamma_g"]), (v["saturation"], 0.0, math.sqrt(v["gamma_b"] / v["gamma_g"])),
              (v["saturation"], 0.0, math.sqrt(v["gamma_r"] / v["gamma_g"]))]
    x = np.arange(256)
    for p, (c, b, g) in zip(range(len(f.sub)), params):
        if c == 1 and b == 0 and g == 1:
            continue
        if g == 1 and abs(c) < 7.9:
            k = int(c * 256 * 16)
            plus = _div(int(100.0 * b + 100.0) * 511, 200) - 128 - _div(k, 32)
            t = np.clip((x * k >> 12) + plus, 0, 255)
        else:
            t = []
            for i in range(256):
                y = c * (i / 255 - .5) + .5 + b
                if y > 0:
                    y = y * (1 - v["gamma_weight"]) + math.pow(y, 1 / g) * v["gamma_weight"]
                t.append(0 if y <= 0 else 255 if y >= 1 else int(256 * y))
        _is(t, f, p)


def _div(a, b):
    """C's, for b > 0."""
    return a // b if a >= 0 else -(-a // b)


_LEVELS = [f"{c}{io}{m}" for io, m in (("i", "min"), ("i", "max"), ("o", "min"), ("o", "max")) for c in "rgba"]


def _colorlevels(f, o):
    if o.get("preserve", "none") not in ("none", "0"):
        raise ValueError("preserve is not supported")
    for c, p in zip("rgb", _rgb(f)):
        v = [round(_float(o, f"{c}{k}", d, -1 if k[0] == "i" else 0, 1) * 255) for k, d in (("imin", 0), ("imax", 1), ("omin", 0), ("omax", 1))]
        if v[0] < 0 or v[1] < 0:
            raise ValueError("levels that are measured from each frame")
        if v[0] == v[1]:
            raise ValueError(f"{c}: the input's black and white point are the same")
        k = f32((v[3] - v[2]) / (v[1] - v[0]))
        _is(np.clip(np.trunc((np.arange(256) - v[0]).astype(f32) * k + f32(v[2])), 0, 255), f, p)


PRESETS = {
    "none": {}, "darker": {"m": "0/0 0.5/0.4 1/1"}, "lighter": {"m": "0/0 0.4/0.5 1/1"}, "negative": {"m": "0/1 1/0"},
    "color_negative": {"r": "0.129/1 0.466/0.498 0.725/0", "g": "0.109/1 0.301/0.498 0.517/0", "b": "0.098/1 0.235/0.498 0.423/0"},
    "cross_process": {"r": "0/0 0.25/0.156 0.501/0.501 0.686/0.745 1/1", "g": "0/0 0.25/0.188 0.38/0.501 0.745/0.815 1/0.815",
                      "b": "0/0 0.231/0.094 0.709/0.874 1/1"},
    "increase_contrast": {"m": "0/0 0.149/0.066 0.831/0.905 0.905/0.98 1/1"}, "linear_contrast": {"m": "0/0 0.305/0.286 0.694/0.713 1/1"},
    "medium_contrast": {"m": "0/0 0.286/0.219 0.639/0.643 1/1"}, "strong_contrast": {"m": "0/0 0.301/0.196 0.592/0.6 0.686/0.737 1/1"},
    "vintage": {"r": "0/0.11 0.42/0.51 1/0.95", "g": "0/0 0.50/0.48 1/1", "b": "0/0.22 0.49/0.44 1/0.8"}}


def _points(text):
    if not re.fullmatch(r"\s*[\d.]+/[\d.]+(\s+[\d.]+/[\d.]+)*\s*", text):
        raise ValueError(f"the points '{text}'")
    pts = [tuple(float(v) for v in p.split("/")) for p in text.split()]
    if any(not 0 <= v <= 1 for p in pts for v in p) or any(int(a[0] * 255) >= int(b[0] * 255) for a, b in zip(pts, pts[1:])):
        raise ValueError(f"the points '{text}' are outside of 0..1, or not one after the other")
    return pts


def _byte(v):
    return min(max(int(v), 0), 255)


def _spline(pts):
    """The natural cubic spline."""
    n = len(pts)
    x, y = zip(*pts)
    if n == 1:
        return [_byte(y[0] * 255)] * 256
    h = [b - a for a, b in zip(x, x[1:])]
    r = [0.0] * n
    m = [[0.0, 1.0, 0.0] for _ in range(n)]
    for i in range(1, n - 1):
        r[i] = 6 * ((y[i + 1] - y[i]) / h[i] - (y[i] - y[i - 1]) / h[i - 1])
        m[i] = [h[i - 1], 2 * (h[i - 1] + h[i]), h[i]]
    for i in range(1, n):
        den = m[i][1] - m[i][0] * m[i - 1][2]
        k = 1.0 / den if den else 1.0
        m[i][2] *= k
        r[i] = (r[i] - m[i][0] * r[i - 1]) * k
    for i in range(n - 2, -1, -1):
        r[i] = r[i] - m[i][2] * r[i + 1]
    out = [_byte(y[0] * 255)] * 256
    for i in range(n - 1):
        b = (y[i + 1] - y[i]) / h[i] - h[i] * r[i] / 2. - h[i] * (r[i + 1] - r[i]) / 6.
        c, d = r[i] / 2., (r[i + 1] - r[i]) / (6. * h[i])
        first = int(x[i] * 255)
        for j in range(first, int(x[i + 1] * 255) + 1):
            t = (j - first) * 1. / 255
            out[j] = _byte((y[i] + b * t + c * t * t + d * t * t * t) * 255)
    for j in range(int(x[-1] * 255), 256):
        out[j] = _byte(y[-1] * 255)
    return out


def _sign(v):
    return (v > 0) - (v < 0)


def _pchip(pts):
    n = len(pts)
    x, y = [p[0] * 255 for p in pts], [p[1] * 255 for p in pts]
    if n == 1:
        return [_byte(y[0])] * 256
    h = [b - a for a, b in zip(x, x[1:])]
    m = [(b - a) / w for a, b, w in zip(y, y[1:], h)]
    if n == 2:
        return [_byte(i * m[0] + (y[0] - x[0] * m[0])) for i in range(256)]

    def end(h0, h1, m0, m1):
        d = ((2 * h0 + h1) * m0 - h0 * m1) / (h0 + h1)
        if _sign(d) != _sign(m0):
            return 0.0
        return 3.0 * m0 if _sign(m0) != _sign(m1) and abs(d) > 3. * abs(m0) else d
    d = [end(h[0], h[1], m[0], m[1])]
    for i in range(n - 2):
        if _sign(m[i + 1]) != _sign(m[i]) or m[i] == 0 or m[i + 1] == 0:
            d.append(0.0)
        else:
            a, b = 2 * h[i + 1] + h[i], h[i + 1] + 2 * h[i]
            d.append((a + b) / (a / m[i] + b / m[i + 1]))
    d.append(end(h[-1], h[-2], m[-1], m[-2]))

    def half(t, v, s):
        t2 = t * t
        t3 = t2 * t
        return v * (3.0 * t2 - 2.0 * t3) + s * (t3 - t2)
    out = []
    for i in range(256):
        if i < x[0]:
            out.append(_byte(y[0]))
        elif i >= x[-1]:
            out.append(_byte(y[-1]))
        else:
            k = next(k for k in range(n - 1) if i < x[k + 1])
            t = (i - x[k]) / h[k]
            out.append(_byte(half(1 - t, y[k], -h[k] * d[k]) + half(t, y[k + 1], h[k] * d[k + 1])))
    return out


def _curves(f, o):
    if "psfile" in o or "plot" in o:
        raise ValueError("psfile and plot are not supported")
    preset = _choice(o, "preset", "none", PRESETS)
    curve = _choice(o, "interp", "natural", {"natural": _spline, "pchip": _pchip, "0": _spline, "1": _pchip})
    text = {"m": o.get("master") or preset.get("m")} | {c: o.get(n) or o.get("all") or preset.get(c) for c, n in (("r", "red"), ("g", "green"), ("b", "blue"))}
    t = {c: curve(_points(v)) if v and v.strip() else list(range(256)) for c, v in text.items()}
    for c, p in zip("rgb", _rgb(f)):
        _is([t["m"][v] for v in t[c]] if text["m"] else t[c], f, p)


# --- windows

def _boxblur(f, o):
    sw, sh = f.sub[-1] if len(f.sub) == 3 else (0, 0)
    env = {"w": f.w, "h": f.h, "cw": -(-f.w >> sw), "ch": -(-f.h >> sh), "hsub": 1 << sw, "vsub": 1 << sh}
    luma, power = o.get("luma_radius", "2"), _int(o, "luma_power", 2, 0, 64)
    chroma = _int(o, "chroma_power", -1, -1, 64)
    for p in range(len(f.sub)):
        r = whole(evaluate("boxblur", o.get("chroma_radius", luma) if p else luma, env), "a radius")
        n = (power if chroma < 0 else chroma) if p else power
        if r < 0 or 2 * r > min(f.size(p)):
            raise ValueError(f"the radius {r} for a plane of {f.size(p)}")
        if r and n:
            f.on([p], "boxblur", radius=r, power=n)


def _avgblur(f, o):
    x, y = _int(o, "sizeX", 1, 1, 1024), _int(o, "sizeY", 0, 0, 1024)
    h, w = f.size(1 if len(f.sub) > 1 else 0)
    for p in _planes(o, f):
        f.on([p], "avgblur", radius_x=min(w // 2, x), radius_y=min(h // 2, y or x))


def _unsharp(f, o):
    if f.h < 4 * (_int(o, "luma_msize_y", 5, 3, 23) // 2):
        raise ValueError(f"{f.h} rows: ffmpeg divides them into 0 parts and writes none")
    for p in range(3):
        k = "chroma" if p else "luma"
        x, y = (_int(o, f"{k}_msize_{a}", 5, 3, 23) for a in "xy")
        amount = int(float(f32(_float(o, f"{k}_amount", 0 if p else 1, -2, 5))) * 65536)
        if x % 2 == 0 or y % 2 == 0 or (x // 2 + y // 2) * 2 > 25:
            raise ValueError(f"the window {x}x{y}")
        if amount:
            if (x // 2 + y // 2) * 2 > 22:
                raise ValueError(f"the window {x}x{y} leaves 32 bits")
            f.on([p], "unsharp", size_x=x, size_y=y, amount=amount)


def _median(f, o):
    if _int(o, "radius", 1, 1, 127) != 1 or _int(o, "radiusV", 0, 0, 127) > 1 or _float(o, "percentile", .5, 0, 1) != .5:
        raise ValueError("only the median of 3x3")
    for p in _planes(o, f):
        f.on([p], "median")


def neighbour(name):
    def add(f, o):
        bits = {"coordinates": _int(o, "coordinates", 255, 0, 255)} if name in ("erosion", "dilation") else {}
        for p in range(len(f.sub)):
            t = _int(o, f"threshold{p}", 65535, 0, 65535)
            if t == 0:
                continue  # ffmpeg copies the plane
            if bits == {"coordinates": 255} and t >= 255:
                f.lines[p].append(f"ff.{name}")
            else:
                f.on([p], f"{name}_limited" if bits else name, **bits, threshold=min(t, 255))
    return add


def _edges(name):
    def add(f, o):
        scale, delta = float(f32(_float(o, "scale", 1, 0, 65535))), float(f32(_float(o, "delta", 0, -65535, 65535)))
        if name == "sobel" and (delta < 0 or scale != 1 and delta != 0):  # the version for AVX-512 rounds once, and makes 255 of -1
            raise ValueError("a scale and a delta: the result depends on the processor")
        for p in _planes(o, f):
            f.on([p], name, scale=scale, delta=delta, border=f.like[0])
    return add


def _pixelize(f, o):
    w, h = (_int(o, k, 16, 1, 1024) for k in ("width", "height"))
    mode = _choice(o, "mode", "avg", {"avg": "avg", "min": "min", "max": "max", "0": "avg", "1": "min", "2": "max"})
    sw, sh = f.sub[-1] if len(f.sub) == 3 else (0, 0)
    w, h = max(1, w >> sw), max(1, h >> sh)
    for p in _planes(o, f):
        f.on([p], "pixelize", width=w if p in (1, 2) else w << sw, height=h if p in (1, 2) else h << sh, mode=mode)


# --- pixels that move

def _pad(f, o):
    if o.get("eval", "init") not in ("init", "0") or number(o.get("aspect", "0").replace(":", "/")) != 0:
        raise ValueError("eval=frame, or an aspect")
    sw, sh = f.sub[-1]
    env = {"in_w": f.w, "iw": f.w, "in_h": f.h, "ih": f.h, "a": f.w / f.h, "hsub": 1 << sw, "vsub": 1 << sh}
    env |= dict.fromkeys(("out_w", "ow", "out_h", "oh", "x", "y"), math.nan)

    def let(key, default, names, none=None):
        v = evaluate("pad", o.get(key, default), env)
        n = 0 if none is None and math.isnan(v) else whole(v, key)
        env.update(dict.fromkeys(names, float(n or none or 0) if none else v))
        return n or none or 0
    if not re.search(r"\b(ow|oh|out_w|out_h)\b", o.get("width", "iw")):
        let("width", "iw", ("out_w", "ow"), f.w if o.get("width", "iw") == "0" else None)
    h = let("height", "ih", ("out_h", "oh"), f.h)
    w = let("width", "iw", ("out_w", "ow"), f.w)
    if not re.search(r"\by\b", o.get("x", "0")):
        let("x", "0", ("x",))
    y = whole(evaluate("pad", o.get("y", "0"), env), "y")
    env["y"] = float(y)
    x = whole(evaluate("pad", o.get("x", "0"), env), "x")
    x = _div(w - f.w, 2) if x < 0 or x + f.w > w else x
    y = _div(h - f.h, 2) if y < 0 or y + f.h > h else y
    w, h, x, y = w >> sw << sw, h >> sh << sh, x >> sw << sw, y >> sh << sh
    if w < f.w or h < f.h or x < 0 or y < 0 or x + f.w > w or y + f.h > h:
        raise ValueError(f"{f.w}x{f.h} at {x},{y} in {w}x{h}")
    c = fill(f, colour(o.get("color", "black")))
    if f.w % (1 << sw) or f.h % (1 << sh):
        raise ValueError(f"{f.w}x{f.h} of {f.fmt}: the last pixels depend on how ffmpeg keeps the frame")
    if (w, h) == (f.w, f.h):
        return
    for p, (a, b) in enumerate(f.sub):
        f.on([p], "pad", x=x >> a, y=y >> b, width=w >> a, height=h >> b, value=c[p])
    f.w, f.h = w, h


def _fillborders(f, o):
    sides = [_int(o, k, 0, 0, 2 ** 31 - 1) for k in ("left", "right", "top", "bottom")]
    names = ("smear", "mirror", "fixed", "reflect", "wrap", "fade", "margins")
    mode = _choice(o, "mode", "smear", dict(zip(names, names)) | {str(i): n for i, n in enumerate(names)})
    if mode == "margins":
        raise ValueError("mode=margins")
    rgba = colour(o.get("color", "black"))
    # RGB_TO_Y_BT709 and the like are of other filters: this one takes 601 in the limited range
    c = [dict(zip("rgb", rgba))[k] for k in f.comps] if f.fmt == "gbrp" else ccir(rgba)
    for p, (sw, sh) in enumerate(f.sub):
        a, b, t, e = sides[0] >> sw, sides[1] >> sw, sides[2] >> sh, sides[3] >> sh
        h, w = f.size(p)
        if w < a + b or h < t + e or w <= max(a, b) or h <= max(t, e) or w < 2 * max(a, b) or h < 2 * max(t, e) or w == a + b or h == t + e:
            raise ValueError(f"borders that are wider than half of the plane {w}x{h}")
        if mode in ("mirror", "reflect", "wrap") and any(i + j + max(i, j) + 1 > n for i, j, n in ((a, b, w), (t, e, h))):
            raise ValueError(f"borders made from what is a border itself, in a plane {w}x{h}")
        if a or b or t or e:
            f.on([p], "fillborders", left=a, right=b, top=t, bottom=e, mode=mode, value=c[p])


def ccir(rgba):
    """RGB_TO_Y_CCIR and the others."""
    r, g, b = rgba[:3]
    y, u, v = [[int(k * m / 255 * 1024 + .5) for k in ks] for ks, m in (((.299, .587, .114), 219), ((.16874, .33126, .5), 224), ((.5, .41869, .08131), 224))]
    return [(y[0] * r + y[1] * g + y[2] * b + 512 + (16 << 10)) >> 10, ((-u[0] * r - u[1] * g + u[2] * b + 511) >> 10) + 128,
            ((v[0] * r - v[1] * g - v[2] * b + 511) >> 10) + 128]


def _shift(planes):
    def add(f, o):
        edge = _choice(o, "edge", "smear", {"smear": "smear", "wrap": "wrap", "0": "smear", "1": "wrap"})
        for p, k in planes:
            x, y = (_int(o, k + a, 0, -255, 255) for a in "hv")
            h, w = f.size(p)
            if edge == "wrap" and (abs(x) > w or abs(y) > h):
                raise ValueError("a shift that is more than the plane")
            if x or y:
                f.on([p], "chromashift", x=x, y=y, edge=edge)
    return add


def _swapuv(f, o):
    f.flush()
    f.names[1], f.names[2] = f.names[2], f.names[1]


def _shuffleplanes(f, o):
    m = [_int(o, f"map{i}", i, 0, 3) for i in range(4)]
    chroma = len(f.sub) == 3 and f.sub[1] != (0, 0)
    if any(k >= len(f.sub) or chroma and (i in (1, 2)) != (k in (1, 2)) for i, k in enumerate(m)):
        raise ValueError(f"these maps would convert {f.fmt} (map3 counts too)")
    f.flush()
    f.names = [f.names[k] for k in m[:len(f.sub)]]


def _extractplanes(f, o):
    names = o.get("planes", "r").split("+")
    comps = "y" if f.fmt == "gray" else f.comps
    if len(set(names)) != len(names) or any(n not in comps for n in names):
        raise ValueError(f"planes {'+'.join(names)} of {f.fmt}")
    f.flush()
    out = []
    for n in sorted(names, key="yuvrgb".index):
        p = comps.index(n)
        g = f.fork()
        h, w = f.size(p)
        g._be("gray", w, h)
        g.names = [f.names[p]]
        out.append(g)
    return out


def _mapping(o):
    if "mapping" in o:
        m = int(o["mapping"], 0) if re.fullmatch(r"0x[0-3]+|\d+", o["mapping"]) else 99
        n = 1 if o.get("format") in ("gray", "gray8") else 3
        out = [(m >> 8 * (n - 1 - i) + 4 & 15, m >> 8 * (n - 1 - i) & 15) for i in range(n)]
    else:
        out = [(_int(o, f"map{i}s", 0, 0, 3), _int(o, f"map{i}p", 0, 0, 3)) for i in range(3)]
    if any(a > 3 or b > 3 for a, b in out):
        raise ValueError(f"the mapping {o['mapping']}")
    return out


def _mergeplanes(fs, o):
    fmt = o.get("format", "yuva444p")
    if fmt not in (*P4, "gbrp"):
        raise ValueError(f"the format {fmt}")
    if any(f.fmt in ("rgb24", "bgr24") for f in fs):
        raise ValueError("packed frames")
    m = _mapping(o)
    out = fs[0].fork()
    out._be(fmt, fs[0].w, fs[0].h)
    for f in fs:
        f.flush()
    for p, (s, k) in enumerate(m):
        if k >= len(fs[s].sub) or fs[s].size(k) != out.size(p):
            raise ValueError(f"the plane {k} of the input {s} as the plane {p} of {fmt}")
    out.names = [fs[s].names[k] for s, k in m]
    return out


def _field(f, o):
    kind = _choice(o, "type", "top", {"top": "top", "bottom": "bottom", "0": "top", "1": "bottom"})
    h = (f.h + (kind == "top")) // 2
    for p, (_, sh) in enumerate(f.sub):
        rows = f.size(p)[0]
        if (rows + (kind == "top")) // 2 != -(-h >> sh):
            raise ValueError(f"{f.h} rows of {f.fmt}")
        f.on([p], "field", type=kind)
    f.h = h


def _il(f, o):
    modes = {"none": "none", "i": "interleave", "interleave": "interleave", "d": "deinterleave", "deinterleave": "deinterleave"}
    if any(f.size(p)[0] % 2 for p in range(len(f.sub))):
        raise ValueError("a plane with an odd number of rows: the last one is not written")
    for p in range(len(f.sub)):
        k = "luma" if p == 0 or f.fmt in ("rgb24", "bgr24") else "chroma"
        mode, swap = _choice(o, f"{k}_mode", "none", modes), switch(o.get(f"{k}_swap", "0"))
        if mode != "none" or swap:
            f.on([p], "il", mode=mode, swap=int(swap))


def _drawn(f, o, name):
    """x, y, w, h and the thickness: each may depend on the others, so they are worked out six times."""
    sw, sh = f.sub[-1]
    env = {"in_h": f.h, "ih": f.h, "in_w": f.w, "iw": f.w, "hsub": sw, "vsub": sh}
    env |= dict.fromkeys(("x", "y", "h", "w", "t", "fill"), math.nan)
    for _ in range(6):
        for k, default, most in (("x", "0", lambda: f.w), ("y", "0", lambda: f.h), ("w", "0", lambda: f.w - part(env["x"])),
                                 ("h", "0", lambda: f.h - part(env["y"])), ("t", "3" if name == "drawbox" else "1", lambda: 2 ** 31 - 1)):
            env["fill"] = env["max"] = float(most())
            env[k] = evaluate(name, o.get(k, default), env)
    x, y, w, h, t = (whole(env[k], k) for k in "xywht")
    return x, y, w if w > 0 else f.w, h if h > 0 else f.h, t


def part(v):
    return int(v) if math.isfinite(v) else 0


def _draw(name):
    def add(f, o):
        x, y, w, h, t = _drawn(f, o, name)
        rows, cols = np.arange(f.h), np.arange(f.w)
        if name == "drawbox":
            row, col = ((rows >= y) & (rows < y + h)), ((cols >= x) & (cols < x + w))
            row_out, col_out = row & (rows - y >= t) & (y + h - 1 - rows >= t), col & (cols - x >= t) & (x + w - 1 - cols >= t)
        else:
            row, col = rows >= 0, cols >= 0
            row_out, col_out = (rows - y) % h >= t, (cols - x) % w >= t
        invert = o.get("color", "black") == "invert"
        rgba = (0, 0, 0, 255) if invert else colour(o.get("color", "black"))
        v = np.arange(256)
        for p, (sw, sh) in enumerate(f.sub):
            if invert and p and f.fmt in P4:
                continue
            if invert:
                table = 255 - v
            elif f.fmt in P4:
                a = rgba[3] / 255
                table = np.trunc((1 - a) * v + a * ccir(rgba)[p])
            else:
                a = f32(rgba[3]) / f32(255)
                table = np.trunc((f32(1) - a) * v.astype(f32) + a * f32(dict(zip("rgb", rgba))[f.comps[p]]))

            def count(m, s):  # the pixels of the luma in it, for each of the plane
                return [int(v) for v in np.add.reduceat(m.astype(int), np.arange(0, len(m), 1 << s))]
            f.on([p], "draw", table=[int(v) for v in table], rows=count(row, sh), cols=count(col, sw), rows_out=count(row_out, sh), cols_out=count(col_out, sw))
    return add


# --- several planes

def _hue(f, o):
    never = ("n", "pts", "r", "t", "tb")
    if "h" in o and "H" in o:
        raise ValueError("h and H")
    h = f32(evaluate("hue", o["H"], {}, never)) if "H" in o else f32(evaluate("hue", o.get("h", "0"), {}, never) * math.pi / 180)
    s, b = (f32(min(max(f32(evaluate("hue", o.get(k, d), {}, never)), -10), 10)) for k, d in (("s", "1"), ("b", "0")))
    sin, cos = (lrint(g(float(h)) * 65536 * float(s), "hue") for g in (math.sin, math.cos))
    if b:
        _is([_byte(v) for v in np.arange(256) + float(b) * 25.5], f, 0)
    f.on([1, 2], "hue", sin=sin, cos=cos)


_LUMA = {"bt709": (.7152, .0722, .2126), "fcc": (.59, .11, .3), "bt601": (.587, .114, .299), "smpte240m": (.701, .087, .212), "bt2020": (.678, .0593, .2627)}


def _colormatrix(f, o):
    if f.fmt == "yuv420p" and f.h % 2:
        raise ValueError("an odd number of rows: ffmpeg writes a row behind the image")
    names = {n: n for n in _LUMA} | dict.fromkeys(("bt470", "bt470bg", "smpte170m"), "bt601")
    if "src" not in o and f.matrix not in _LUMA:
        raise ValueError("src is not given, and not known of the frames")
    src, dst = _choice(o, "src", f.matrix, names), _choice(o, "dst", None, names)
    if src == dst and "src" in o:
        raise ValueError("src and dst are the same")

    def matrix(k):
        k = list(_LUMA[k])
        b, r = .5 / (k[1] - 1), .5 / (k[2] - 1)
        return [k, [b * k[0], .5, b * k[2]], [r * k[0], r * k[1], .5]]

    def inverse(m):
        (a, b, c), (d, e, g), (h, i, j) = m
        det = 1 / (a * (e * j - g * i) - b * (d * j - g * h) + c * (d * i - e * h))
        return [[det * (e * j - g * i), det * (c * i - b * j), det * (b * g - c * e)], [det * (g * h - d * j), det * (a * j - c * h), det * (c * d - a * g)],
                [det * (d * i - e * h), det * (b * h - a * i), det * (a * e - b * d)]]
    rgb, yuv = inverse(matrix(src)), matrix(dst)
    m = [[y[0] * rgb[0][j] + y[1] * rgb[1][j] + y[2] * rgb[2][j] for j in range(3)] for y in yuv]
    n = [[int(v * 65536 - .5 + 2 ** -52) if v < 0 else int(v * 65536 + .5) for v in row] for row in m]
    f.on([0, 1, 2], "colormatrix", coefficients=[n[0][1], n[0][2], n[1][1], n[1][2], n[2][1], n[2][2]])
    f.matrix = dst


_MIXER = [a + b for a in "rgba" for b in "rgba"]


def _colorchannelmixer(f, o):
    if o.get("pc", "none") not in ("none", "0") or _float(o, "pa", 0, 0, 1) != 0:
        raise ValueError("pc is not supported")
    gain = {k: _float(o, k, int(k[0] == k[1]), -2, 2) for k in _MIXER}
    f.on(_rgb(f), "colorchannelmixer", tables=[round(i * gain[a + b]) for a in "rgb" for b in "rgb" for i in range(256)])


def _floats(o, keys, default, lo, hi):
    return [float(f32(_float(o, k, default, lo, hi))) for k in keys]


def _colorbalance(f, o):
    if switch(o.get("pl", "0")):
        raise ValueError("pl is not supported")
    f.on(_rgb(f), "colorbalance", **{n: _floats(o, [c + n[0] for c in "rgb"], 0, -1, 1) for n in ("shadows", "midtones", "highlights")})


def _gbr(f):
    return [f.comps.index(c) for c in "gbr"]


def _vibrance(f, o):
    luma = [float(f32(_float(o, k, d, 0, 1))) for k, d in (("glum", .715158), ("blum", .212656), ("rlum", .072186))]
    f.on(_gbr(f), "vibrance", intensity=_floats(o, ["intensity"], 0, -2, 2)[0], balance=_floats(o, ["gbal", "bbal", "rbal"], 1, -10, 10),
         luma=luma, alternate=int(switch(o.get("alternate", "0"))))


def _colorcontrast(f, o):
    contrast, weights = _floats(o, ["rc", "gm", "by"], 0, -1, 1), _floats(o, ["rcw", "gmw", "byw"], 0, 0, 1)
    if f32(weights[1]) + f32(weights[2]) + f32(weights[0]) > np.finfo(f32).eps:
        f.on(_gbr(f), "colorcontrast", contrast=contrast, weights=weights, preserve=_floats(o, ["pl"], 0, 0, 1)[0])


def _colorcorrect(f, o):
    if o.get("analyze", "manual") not in ("manual", "0"):
        raise ValueError("analyze measures each frame")
    f.on([0, 1, 2], "colorcorrect", out=[1, 2], low=_floats(o, ["bl", "rl"], 0, -1, 1), high=_floats(o, ["bh", "rh"], 0, -1, 1),
         saturation=_floats(o, ["saturation"], 1, -3, 3)[0])


# --- several images

def _split(f, o):
    n = _int(o, "outputs", 2, 1, 100)
    f.flush()
    return [f.fork() for _ in range(n)]


def _both(fs, name, p, **attrs):
    fs[0].on([p], name, others=fs[1:], **attrs)


def _hstack(fs, o):
    _alike(fs, False)
    f = fs[0]
    if any(g.h != f.h for g in fs):
        raise ValueError("inputs of different heights")
    if any(g.w % (1 << f.sub[-1][0]) for g in fs[:-1]):
        raise ValueError("an odd width before the last")
    for p in range(len(f.sub)):
        _both(fs, "hstack", p)
    f.w = sum(g.w for g in fs)
    return f


def _vstack(fs, o):
    _alike(fs, False)
    f = fs[0]
    if any(g.w != f.w for g in fs):
        raise ValueError("inputs of different widths")
    if any(g.h % (1 << f.sub[-1][1]) for g in fs[:-1]):
        raise ValueError("an odd height before the last")
    for p in range(len(f.sub)):
        _both(fs, "vstack", p)
    f.h = sum(g.h for g in fs)
    return f


def _grid(text):
    m = re.fullmatch(r"(\d+)x(\d+)", text)
    if not m or not int(m[1]) * int(m[2]):
        raise ValueError(f"xstack: the grid {text}")
    return int(m[1]), int(m[2])


def _xstack(fs, o):
    _alike(fs, False)
    at = []
    if "grid" in o or "layout" not in o:
        if "layout" in o or "grid" not in o and len(fs) != 2:
            raise ValueError("one of grid and layout")
        cols, rows = _grid(o.get("grid", "2x1"))
        y = 0
        for r in range(rows):
            row, x = fs[r * cols:(r + 1) * cols], 0
            if any(g.h != row[0].h for g in row) or sum(g.w for g in row) != sum(g.w for g in fs[:cols]):
                raise ValueError("inputs that make no grid")
            for g in row:
                at.append((x, y))
                x += g.w
            y += row[0].h
    else:
        parts = o["layout"].split("|")
        if len(parts) != len(fs):
            raise ValueError(f"a layout for {len(parts)} inputs")
        for i, part_ in enumerate(parts):
            if not re.fullmatch(r"([wh]?\d+\+)*[wh]?\d+_([wh]?\d+\+)*[wh]?\d+", part_):
                raise ValueError(f"the layout {part_}")
            xy = []
            for side in part_.split("_"):
                v = 0
                for t in side.split("+"):
                    k = int(t[1:]) if t[0] in "wh" else -1
                    if k == i or k >= len(fs):
                        raise ValueError(f"the layout {part_}")
                    v += {"w": lambda: fs[k].w, "h": lambda: fs[k].h}.get(t[0], lambda: int(t))()
                xy.append(v)
            at.append(tuple(xy))
    w, h = max(x + g.w for (x, _), g in zip(at, fs)), max(y + g.h for (_, y), g in zip(at, fs))
    seen = np.zeros((h, w), bool)
    for (x, y), g in zip(at, fs):
        seen[y:y + g.h, x:x + g.w] = True
    text = o.get("fill", "none")
    if text == "none" and not seen.all():
        raise ValueError("pixels that no input covers, without fill")
    f = fs[0]
    c = [0] * 3 if text == "none" else fill(f, colour(text))
    sw, sh = f.sub[-1]
    if any(v % (1 << s) for (x, y), g in zip(at, fs) for v, s in ((x, sw), (y, sh))):
        raise ValueError("odd positions")
    for p, (a, b) in enumerate(f.sub):
        f.on([p], "pad", x=at[0][0] >> a, y=at[0][1] >> b, width=-(-w >> a), height=-(-h >> b), value=c[p])
    f.w, f.h = w, h
    for (x, y), g in zip(at[1:], fs[1:]):
        for p, (a, b) in enumerate(f.sub):
            _both([f, g], "overlay", p, x=x >> a, y=y >> b)
    return f


def _overlay(fs, o):
    """Of frames without alpha, which ffmpeg gives one that is opaque."""
    _alike(fs, False)
    f, g = fs
    wants = {"yuv420": "yuv420p", "yuv422": "yuv422p", "yuv444": "yuv444p", "gbrp": "gbrp"}
    if o.get("format", "yuv420") not in wants or wants[o.get("format", "yuv420")] != f.fmt:
        raise ValueError(f"format={o.get('format', 'yuv420')} would convert {f.fmt}")
    if o.get("alpha", "straight") not in ("straight", "0"):
        raise ValueError("alpha=premultiplied")
    sw, sh = f.sub[-1]
    env = {"main_w": f.w, "W": f.w, "main_h": f.h, "H": f.h, "overlay_w": g.w, "w": g.w, "overlay_h": g.h, "h": g.h, "hsub": 1 << sw, "vsub": 1 << sh, "x": math.nan, "y": math.nan}
    for k in "xyx":
        env[k] = evaluate("overlay", o.get(k, "0"), env, ("n", "t", "pos"))
    x, y = whole(env["x"], "x") >> sw << sw, whole(env["y"], "y") >> sh << sh
    for p, (a, b) in enumerate(f.sub):
        _both(fs, "overlay", p, x=x >> a, y=y >> b)
    return f


_BLENDS = {
    "grainmerge": lambda a, b: np.clip(a + b - 128, 0, 255), "grainextract": lambda a, b: np.clip(128 + a - b, 0, 255),
    "multiply128": lambda a, b: np.clip(np.trunc((((a - 128) * b).astype(f32) / f32(32)) + f32(128)), 0, 255),
    "negation": lambda a, b: 255 - abs(255 - a - b), "extremity": lambda a, b: abs(255 - a - b),
    "overlay": lambda a, b: np.where(a < 128, 2 * (a * b // 255), 255 - 2 * ((255 - a) * (255 - b) // 255)),
    "hardlight": lambda a, b: np.where(b < 128, 2 * (a * b // 255), 255 - 2 * ((255 - a) * (255 - b) // 255)),
    "hardmix": lambda a, b: np.where(a < 255 - b, 0, 255), "heat": lambda a, b: _heat(a, b), "freeze": lambda a, b: _heat(b, a),
    "divide": lambda a, b: np.where(b == 0, 255, np.minimum(255 * a // np.maximum(b, 1), 255)), "dodge": lambda a, b: _dodge(a, b), "burn": lambda a, b: _burn(a, b),
    "softlight": lambda a, b: np.clip(a * a // 255 + 2 * (b * (a * (255 - a) // 255) // 255), 0, 255), "exclusion": lambda a, b: a + b - 2 * a * b // 255,
    "pinlight": lambda a, b: np.where(b < 128, np.minimum(a, 2 * b), np.maximum(a, 2 * (b - 128))), "phoenix": lambda a, b: np.minimum(a, b) - np.maximum(a, b) + 255,
    "reflect": lambda a, b: _reflect(a, b), "glow": lambda a, b: _reflect(b, a), "and": lambda a, b: a & b, "or": lambda a, b: a | b, "xor": lambda a, b: a ^ b,
    "vividlight": lambda a, b: np.where(a < 128, _burn(2 * a, b), _dodge(2 * (a - 128), b)),
    "linearlight": lambda a, b: np.clip(np.where(b < 128, b + 2 * a - 255, b + 2 * (a - 128)), 0, 255),
    "softdifference": lambda a, b: np.clip(np.where(a > b, np.where(b == 255, 0, (a - b) * 255 // np.maximum(255 - b, 1)), np.where(b == 0, 0, (b - a) * 255 // np.maximum(b, 1))), 0, 255),
    "geometric": lambda a, b: np.rint(np.sqrt((a * b).astype(f32))), "harmonic": lambda a, b: 2 * a * b // np.maximum(a + b, 1),
    "bleach": lambda a, b: 255 - a - b, "stain": lambda a, b: 510 - a - b,
    "hardoverlay": lambda a, b: np.where(a == 255, 255, np.minimum(255, 255 * b // np.maximum(510 - 2 * a, 1) * (a > 128) + 2 * a * b // 255 * (a <= 128))),
    "addition": lambda a, b: np.minimum(255, a + b), "subtract": lambda a, b: np.maximum(0, a - b), "average": lambda a, b: (a + b) // 2, "darken": np.minimum,
    "lighten": np.maximum, "difference": lambda a, b: abs(a - b), "multiply": lambda a, b: a * b // 255, "screen": lambda a, b: 255 - (255 - a) * (255 - b) // 255}
_MODES = {"addition128": "grainmerge", "difference128": "grainextract"} | {n: n for n in (*_BLENDS, "normal")}


def _heat(a, b):
    return np.where(a == 0, 0, 255 - np.minimum((255 - b) * (255 - b) // np.maximum(a, 1), 255))


def _burn(a, b):
    return np.where(a == 0, a, np.maximum(0, 255 - ((255 - b) << 8) // np.maximum(a, 1)))


def _dodge(a, b):
    return np.where(a == 255, a, np.minimum(255, (b << 8) // np.maximum(255 - a, 1)))


def _reflect(a, b):
    return np.where(b == 255, b, np.minimum(255, a * a // np.maximum(255 - b, 1)))


def _pairs():
    """All (x, y), in the order of a table of lut2."""
    y, x = np.mgrid[:256, :256]
    return x.ravel(), y.ravel()


def _pair_table(f, name, text, names, env, never):
    e = Expression(text, (*names, *env, *never))
    if e.used & set(never):
        raise ValueError(f"'{text}' depends on the place or the time")
    out, env = [], dict(env)
    for x, y in zip(*_pairs()):
        env.update(zip(names, (float(x), float(y)) * 2))
        v = e(env)
        if math.isnan(v) or not -1 < v < (256 if name == "blend" else 65536):
            raise ValueError(f"'{text}' of {x} and {y} is {v:g}")
        out.append(min(int(v), 255))
    return out


def _blend(fs, o):
    _alike(fs)
    f = fs[0]
    whole_ = _float(o, "all_opacity", 1, 0, 1)
    for p, (sw, sh) in enumerate(f.sub):
        mode = _choice(o, "all_mode" if "all_mode" in o else f"c{p}_mode", "normal", _MODES)
        k = whole_ if whole_ < 1 else _float(o, f"c{p}_opacity", 1, 0, 1)
        text = o.get(f"c{p}_expr", o.get("all_expr"))
        if text is not None:
            h, w = f.size(p)
            env = {"W": w, "H": h, "SW": w / f.w, "SH": h / f.h}
            _both(fs, "lut2", p, table=_pair_table(f, "blend", text, ("A", "B", "TOP", "BOTTOM"), env, ("X", "Y", "T", "N")))
        elif k == 0 and mode != "normal" or mode == "normal" and k == 1:
            continue  # the first input
        elif mode == "normal" or mode in vision_filters.BLEND and k == 1:
            _both(fs, "blend", p, mode=mode, opacity=float(f32(k)))
        else:
            a, b = _pairs()
            v = _BLENDS[mode](a, b)
            v = np.trunc(a.astype(f32) + (v - a).astype(f32) * f32(k)) if k < 1 or mode in ("bleach", "stain") else v
            if v.min() < 0 or v.max() > 255:
                raise ValueError(f"{mode} leaves 0..255, and what then happens depends on the compiler")
            _both(fs, "lut2", p, table=[int(i) for i in v])
    return f


def _lut2(fs, o):
    _alike(fs)
    f = fs[0]
    if _int(o, "d", 0, 0, 16) not in (0, 8):
        raise ValueError("more than 8 bits")
    for p in range(len(f.sub)):
        text = o.get(f"c{p}", "x")
        if text != "x":
            _both(fs, "lut2", p, table=_pair_table(f, "lut2", text, ("x", "y"), {"w": f.w, "h": f.h, "bdx": 8, "bdy": 8}, ()))
    return f


def _masked(name):
    def add(fs, o):
        _alike(fs)
        attrs = {}
        if name == "maskedthreshold":
            attrs = {"threshold": min(_int(o, "threshold", 1, 0, 65535), 255), "mode": _choice(o, "mode", "abs", {"abs": "abs", "diff": "diff", "0": "abs", "1": "diff"})}
        for p in range(len(fs[0].sub)):
            if p in _planes(o, fs[0]):
                _both(fs, name, p, **attrs)
            elif name == "maskedthreshold":  # a plane that is not named is that of the second input
                for f in fs:
                    f.flush()
                fs[0].names[p] = fs[1].names[p]
        return fs[0]
    return add


# --- marks

_RANGE = {"auto": None, "-1": None} | dict.fromkeys(("limited", "tv", "mpeg", "1"), 0) | dict.fromkeys(("full", "pc", "jpeg", "2"), 1)
_SPACE = {"auto": None, "-1": None, "bt709": "bt709", "fcc": "fcc", "bt470bg": "bt601", "smpte170m": "bt601", "smpte240m": "smpte240m", "bt2020nc": "bt2020"}


def _setrange(f, o):
    v = _choice(o, "range", "auto", _RANGE)
    if v is not None:
        if f.fmt not in P4:
            raise ValueError(f"the range of {f.fmt}")
        f.full = bool(v)


def _setparams(f, o):
    _setrange(f, o)
    v = _choice(o, "colorspace", "auto", _SPACE)
    if v is not None:
        f.matrix = v


def _nothing(f, o):
    """What only marks the frames: their pixels are the same."""


def one(f):
    """For a filter with one input: the frame that is changed is the result."""
    return lambda fs, o: f(fs[0], o) or fs[0]


_T = [f"threshold{i}" for i in range(4)]
_CONV = ["planes", "scale", "delta"]
_DRAW = ["x", "y", "w/width", "h/height", "color/c", "t/thickness", "replace"]
_BLUR = [f"{k}_{n}/{k[0]}{n[0]}" for k in ("luma", "chroma", "alpha") for n in ("radius", "power")]
_SHARP = [f"{k}_{n}/{k[0]}{s}" for k in ("luma", "chroma", "alpha") for n, s in (("msize_x", "x"), ("msize_y", "y"), ("amount", "a"))]
FILTERS = {
    "eq": (("gray", "yuv420p", "yuv422p", "yuv444p"), "contrast brightness saturation gamma gamma_r gamma_g gamma_b gamma_weight eval".split(), one(_eq)),
    "colorlevels": (RGBS, [*_LEVELS, "preserve"], one(_colorlevels)),
    "curves": (RGBS, ["preset", "master/m", "red/r", "green/g", "blue/b", "all", "psfile", "plot", "interp"], one(_curves)),
    "boxblur": (PLANAR, _BLUR, one(_boxblur)),
    "avgblur": (PLANAR, ["sizeX", "planes", "sizeY"], one(_avgblur)),
    "unsharp": (P4, _SHARP, one(_unsharp)),
    "median": (PLANAR, ["radius", "planes", "radiusV", "percentile"], one(_median)),
    "erosion": (PLANAR, ["coordinates", *_T], one(neighbour("erosion"))), "dilation": (PLANAR, ["coordinates", *_T], one(neighbour("dilation"))),
    "inflate": (PLANAR, _T, one(neighbour("inflate"))), "deflate": (PLANAR, _T, one(neighbour("deflate"))),
    **{n: (PLANAR, _CONV, one(_edges(n))) for n in ("prewitt", "sobel", "roberts", "scharr", "kirsch")},
    "pixelize": (PLANAR, ["width/w", "height/h", "mode/m", "planes/p"], one(_pixelize)),
    "pad": (ALL, ["width/w", "height/h", "x", "y", "color", "eval", "aspect"], one(_pad)),
    "fillborders": (PLANAR, ["left", "right", "top", "bottom", "mode", "color"], one(_fillborders)),
    "chromashift": (P4, ["cbh", "cbv", "crh", "crv", "edge"], one(_shift([(1, "cb"), (2, "cr")]))),
    "rgbashift": (("gbrp",), ["rh", "rv", "gh", "gv", "bh", "bv", "ah", "av", "edge"], one(_shift([(0, "g"), (1, "b"), (2, "r")]))),
    "swapuv": (P4, [], one(_swapuv)),
    "shuffleplanes": (PLANAR, [f"map{i}" for i in range(4)], one(_shuffleplanes)),
    "extractplanes": (ALL, ["planes"], one(_extractplanes)),
    "mergeplanes": (ALL, ["mapping", "format", *(f"map{i}{k}" for i in range(4) for k in "sp")], _mergeplanes),
    "field": (ALL, ["type"], one(_field)),
    "il": (ALL, ["luma_mode/l", "chroma_mode/c", "alpha_mode/a", "luma_swap/ls", "chroma_swap/cs", "alpha_swap/as"], one(_il)),
    "drawbox": ((*P4, "rgb24", "bgr24"), _DRAW, one(_draw("drawbox"))),
    "drawgrid": ((*P4, "rgb24", "bgr24"), _DRAW, one(_draw("drawgrid"))),
    "hue": (P4, ["h", "s", "H", "b"], one(_hue)),
    "colormatrix": (("yuv420p", "yuv422p", "yuv444p"), ["src", "dst"], one(_colormatrix)),
    "colorchannelmixer": (RGBS, [*_MIXER, "pc", "pa"], one(_colorchannelmixer)),
    "colorbalance": (RGBS, [c + k for k in "smh" for c in "rgb"] + ["pl"], one(_colorbalance)),
    "vibrance": (RGBS, ["intensity", "rbal", "gbal", "bbal", "rlum", "glum", "blum", "alternate"], one(_vibrance)),
    "colorcontrast": (RGBS, ["rc", "gm", "by", "rcw", "gmw", "byw", "pl"], one(_colorcontrast)),
    "colorcorrect": (P4, ["rl", "bl", "rh", "bh", "saturation", "analyze"], one(_colorcorrect)),
    "split": (ALL, ["outputs"], one(_split)),
    "hstack": (ALL, ["inputs", "shortest"], _hstack), "vstack": (ALL, ["inputs", "shortest"], _vstack),
    "xstack": (ALL, ["inputs", "layout", "grid", "shortest", "fill"], _xstack),
    "overlay": (ALL, ["x", "y", "eof_action", "eval", "shortest", "format", "repeatlast", "alpha"], _overlay),
    "blend": (PLANAR, [*(f"c{i}_mode" for i in range(4)), "all_mode", *(f"c{i}_expr" for i in range(4)), "all_expr", *(f"c{i}_opacity" for i in range(4)), "all_opacity",
                       "eof_action", "shortest", "repeatlast"], _blend),
    "lut2": (PLANAR, ["c0", "c1", "c2", "c3", "d", "eof_action", "shortest", "repeatlast"], _lut2),
    "maskedmin": (PLANAR, ["planes"], _masked("maskedmin")), "maskedmax": (PLANAR, ["planes"], _masked("maskedmax")), "maskedmerge": (PLANAR, ["planes"], _masked("maskedmerge")),
    "maskedthreshold": (PLANAR, ["threshold", "planes", "mode"], _masked("maskedthreshold")), "threshold": (PLANAR, ["planes"], _masked("threshold")),
    "setsar": (ALL, ["sar/ratio/r", "max"], one(_nothing)), "setdar": (ALL, ["dar/ratio/r", "max"], one(_nothing)),
    "setfield": (ALL, ["mode"], one(_nothing)), "setrange": (ALL, ["range"], one(_setrange)),
    "setparams": (ALL, ["field_mode", "range", "color_primaries", "color_trc", "colorspace"], one(_setparams)),
}
