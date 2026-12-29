"""ffmpeg filters that move pixels, and others that work with more than 32 bits: their options, as the operators of
scripts/vision_filters_warp.py and scripts/vision_filters_geq.py (scripts/vision_ffmpeg_filters.py has the other filters)."""
import math

import numpy as np

from vision_ffmpeg_filters import (_SPACE, ALPHA, P4, PLANAR, RGBA4, RGBS, YUVA, _alike, _choice, _float, _floats, _int, _planes, _Random, _rgb, chroma_key, colour,
                                   evaluate, f32, fill, one, whole)
from vision_ffmpeg_key import _between, interp3
from vision_ffmpeg_text import Expression, switch
from vision_filters_key import libm

_GBR = ("gray", *P4, "gbrp", "gbrap", *YUVA)


def _background(f, text):
    if text == "none":
        raise ValueError("the pixels outside: with 'none' they are what was in the memory")
    return fill(f, colour(text))


def _sizes(f):
    """The planes of each size: [((h, w), [plane, ...])]"""
    out = {}
    for p in range(len(f.sub)):
        out.setdefault(f.size(p), []).append(p)
    return out.items()


# --- places

_PI, _ONE = 3294199, 1 << 20


def _cdiv(a, b):
    return a // b if a >= 0 else -(-a // b)


def _sine(a):
    """int_sin: of an angle * 2^20, * 2^16."""
    if a < 0:
        a = _PI - a
    a = math.fmod(a, 2 * _PI)
    a = int(a)
    if a >= _PI * 3 // 2:
        a -= 2 * _PI
    if a >= _PI // 2:
        a = _PI - a
    a2, res = _cdiv(a * a, _ONE), 0
    for i in range(2, 11, 2):
        res += a
        a = _cdiv(-a * a2, _ONE * i * (i + 1))
    return (res + 8) >> 4


def _rotate(f, o):
    def turned(size):
        return lambda env, a: float(sum(max(0, v) for v in size(*(float(f32(libm(n)(a))) for n in ("sin", "cos")))))
    chroma = f.sub[1] if len(f.sub) > 2 else (0, 0)
    env = dict.fromkeys(("out_w", "ow", "out_h", "oh"), math.nan)
    env |= {"in_w": f.w, "iw": f.w, "in_h": f.h, "ih": f.h, "hsub": 1 << chroma[0], "vsub": 1 << chroma[1]}
    funcs = {"rotw": turned(lambda s, c: (f.h * s, -f.w * c, f.w * c, -f.h * s)), "roth": turned(lambda s, c: (-f.h * c, -f.w * s, f.h * c, f.w * s))}

    def let(key, default, names):
        e = Expression(o.get(key, default), (*env, "n", "t"), funcs)
        if e.used & {"n", "t"}:
            raise ValueError(f"rotate: '{e.text}' depends on the time")
        v = e(env)
        if names:
            v = whole(v + .5, key) if math.isfinite(v) else v
            env.update(dict.fromkeys(names, float(v)))
        return v
    let("out_w", "iw", ("out_w", "ow"))
    h, w = let("out_h", "ih", ("out_h", "oh")), let("out_w", "iw", ("out_w", "ow"))
    if not (math.isfinite(w) and math.isfinite(h) and 0 < w < 16384 and 0 < h < 16384 and max(f.w, f.h) < 16384):
        raise ValueError(f"rotate to {w}x{h}")
    angle = let("angle", "0", ())
    turn = whole(angle * 65536 * 16, "the angle")
    s, c = _sine(turn), _sine(turn + _PI // 2)
    c0 = _background(f, o.get("fillcolor", "black"))
    old = f.fork()
    for (ih, iw), planes in _sizes(old):
        (sw, sh) = f.sub[planes[0]]
        oh, ow = -(-h >> sh), -(-w >> sw)
        for q, size, lines in ((0, (ih, iw), []), (.5, (iw, ih), ["transpose", "hflip"]), (1, (ih, iw), ["hflip", "vflip"]), (1.5, (iw, ih), ["transpose", "vflip"])):
            if abs(angle - q * math.pi) < 2. ** -23 and (oh, ow) == size:
                for p in planes:
                    f.lines[p] += lines
                break
        else:
            f.on(planes, "rotate", turn=[c, s], width=ow, height=oh, bilinear=int(switch(o.get("bilinear", "1"))), fill=[c0[p] for p in planes])
    f.w, f.h = w, h


def _shear(f, o):
    shear = _floats(o, ("shx", "shy"), 0, -2, 2)
    c, bilinear = _background(f, o.get("fillcolor", "black")), _choice(o, "interp", "bilinear", {"nearest": 0, "bilinear": 1, "0": 0, "1": 1})
    for p, (sw, sh) in enumerate(f.sub):
        f.on([p], "shear", shear=shear, step=[1 << sw, 1 << sh], bilinear=bilinear, fill=c[p])


def _bt709(rgba):
    r, g, b, a = rgba

    def of(k):
        return int(k * 1024 + .5)
    return [(of(.2126 * 219 / 255) * r + of(.7152 * 219 / 255) * g + of(.0722 * 219 / 255) * b + 512 + (16 << 10)) >> 10,
            ((-of(.11457 * 224 / 255) * r - of(.38543 * 224 / 255) * g + of(.5 * 224 / 255) * b + 511) >> 10) + 128,
            ((of(.5 * 224 / 255) * r - of(.45415 * 224 / 255) * g - of(.04585 * 224 / 255) * b + 511) >> 10) + 128, a]


def _lenscorrection(f, o):
    center, k = ([_float(o, n, d, lo, 1) for n in ns] for ns, d, lo in ((("cx", "cy"), .5, 0), (("k1", "k2"), 0, -1)))
    rgba = colour(o.get("fc", "black@0"))
    c = [dict(zip("rgba", rgba))[n] for n in f.comps] if "r" in f.comps else _bt709(rgba)
    bilinear = _choice(o, "i", "nearest", {"nearest": 0, "bilinear": 1, "0": 0, "1": 1})
    for p in range(len(f.sub)):
        f.on([p], "lenscorrection", center=[repr(v) for v in center], k=[repr(v) for v in k], bilinear=bilinear, fill=c[p])


def _cubic(d, a=-.60):
    d = abs(d)
    if d < 1:
        return 1.0 - (a + 3.0) * d * d + (a + 2.0) * d * d * d
    return -4.0 * a + 8.0 * a * d - 5.0 * a * d * d + a * d * d * d if d < 2 else 0.0


def _perspective(f, o):
    if o.get("eval", "init") not in ("init", "0"):
        raise ValueError("perspective: eval=frame")
    if min(n for size, _ in _sizes(f) for n in size) < 2:
        raise ValueError("perspective: a plane of one row or column")
    env = {"W": f.w, "H": f.h}
    r = [[evaluate("perspective", o.get(f"{k}{i}", d), env, ("in", "on")) for k, d in zip("xy", ds)] for i, ds in enumerate((("0", "0"), ("W", "0"), ("0", "H"), ("W", "H")))]
    w, h = f.w, f.h
    if _choice(o, "sense", "source", {"source": 0, "destination": 1, "0": 0, "1": 1}) == 0:
        dx, dy = (r[0][i] - r[1][i] - r[2][i] + r[3][i] for i in (0, 1))
        x6 = (dx * (r[2][1] - r[3][1]) - dy * (r[2][0] - r[3][0])) * h
        x7 = (dy * (r[1][0] - r[3][0]) - dx * (r[1][1] - r[3][1])) * w
        q = (r[1][0] - r[3][0]) * (r[2][1] - r[3][1]) - (r[2][0] - r[3][0]) * (r[1][1] - r[3][1])
        m = [v for i in (0, 1) for v in (q * (r[1][i] - r[0][i]) * h + x6 * r[1][i], q * (r[2][i] - r[0][i]) * w + x7 * r[2][i], q * r[0][i] * w * h)] + [x6, x7, q * w * h]
    else:
        def area(a, b, c, d, e, g):
            return r[a][0] * (r[b][1] - r[c][1]) + r[d][0] * (r[e][1] - r[g][1])
        t0 = area(0, 3, 1, 1, 0, 3) + r[3][0] * (r[1][1] - r[0][1])
        t1 = area(1, 2, 3, 2, 3, 1) + r[3][0] * (r[1][1] - r[2][1])
        t2 = area(0, 3, 2, 2, 0, 3) + r[3][0] * (r[2][1] - r[0][1])
        t3 = area(0, 1, 2, 1, 2, 0) + r[2][0] * (r[0][1] - r[1][1])
        m = [t0 * t1 * w * (r[2][1] - r[0][1]), t0 * t1 * w * (r[0][0] - r[2][0]), t0 * t1 * w * (r[0][1] * r[2][0] - r[0][0] * r[2][1]),
             t1 * t2 * h * (r[1][1] - r[0][1]), t1 * t2 * h * (r[0][0] - r[1][0]), t1 * t2 * h * (r[0][1] * r[1][0] - r[0][0] * r[1][1]),
             t1 * t2 * (r[1][1] - r[0][1]) + t0 * t3 * (r[2][1] - r[3][1]), t1 * t2 * (r[0][0] - r[1][0]) + t0 * t3 * (r[3][0] - r[2][0]),
             t1 * t2 * (r[0][1] * r[1][0] - r[0][0] * r[1][1]) + t0 * t3 * (r[2][0] * r[3][1] - r[2][1] * r[3][0])]
    if not np.isfinite(m).all() or not any(m[6:]):
        raise ValueError("perspective: corners on one line")
    cubic = []
    if _choice(o, "interpolation", "linear", {"linear": 0, "cubic": 1, "0": 0, "1": 1}):
        for i in range(256):
            k = [_cubic(j - i / 256 - 1) for j in range(4)]
            total = sum(k)
            cubic += [round(2048 * v / total) for v in k]
    for _, planes in _sizes(f):
        f.on(planes, "perspective", matrix=[repr(float(v)) for v in m], sub=list(f.sub[planes[0]]), cubic=cubic)


def _displace(fs, o):
    _alike(fs)
    f = fs[0]
    edge = _choice(o, "edge", "smear", {n: n for n in _EDGES} | {str(i): n for i, n in enumerate(_EDGES)})
    blank = [0] * 4 if "r" in f.comps else [16, 128, 128, 0]
    for g in fs:
        g.flush()
    for p in range(len(f.sub)):
        f.on([p], "displace", others=fs[1:], edge=edge, fill=[blank[p]])
    return f


_EDGES = ("blank", "smear", "wrap", "mirror")


def _vignette(f, o):
    if o.get("eval", "init") not in ("init", "0"):
        raise ValueError("vignette: eval=frame")
    if switch(o.get("dither", "1")):
        raise ValueError("vignette: dither=1 goes on from frame to frame; say dither=0")
    if not f.square:
        raise ValueError("vignette: after a filter for the shape of the pixels")
    env = {"w": f.w, "h": f.h}
    angle, x0, y0 = (evaluate("vignette", o.get(k, d), env, ("n", "pts", "r", "t", "tb")) for k, d in (("angle", "PI/5"), ("x0", "w/2"), ("y0", "h/2")))
    if o.get("aspect", "1") not in ("1", "1/1"):
        raise ValueError("vignette: only aspect=1")
    angle = float(f32(min(max(f32(angle), f32(0)), f32(math.pi / 2))))
    back = _choice(o, "mode", "forward", {"forward": 0, "backward": 1, "0": 0, "1": 1})
    chroma = "r" not in f.comps
    for p, (sw, sh) in enumerate(f.sub):
        f.on([p], "vignette", place=[repr(float(v)) for v in (angle, x0, y0, 1, 1, f.w, f.h)], step=[1 << sw, 1 << sh], backward=back, chroma=int(chroma and p in (1, 2)))


# --- more

def _deband(f, o):
    n = len(f.sub)
    thr = [int(f32(255) * f32(_float(o, f"{i + 1}thr", .02, .00003, .5))) for i in range(4)]
    far, turn = _int(o, "range", 16, -2 ** 31, 2 ** 31 - 1), float(f32(_float(o, "direction", 2 * math.pi, -2 * math.pi, 2 * math.pi)))
    blur, both = (int(switch(o.get(k, d))) for k, d in (("blur", "1"), ("coupling", "0")))
    if both and f.fmt not in ("yuv444p", "yuva444p", "gbrp", "gbrap"):
        raise ValueError(f"deband: coupling would convert {f.fmt}")
    for planes in [list(range(n))] if both else [[p] for p in range(n)]:
        f.on(planes, "deband", threshold=[thr[p] for p in planes], offset=[far, turn], blur=blur, coupling=both)


_FLAGS = {"u": 1, "t": 2, "a": 8, "p": 16}


def _noise(f, o):
    def flags(key):
        text = o.get(key, "")
        if not all(v in _FLAGS for v in text.split("+") if v):
            raise ValueError(f"noise: {key}={text}")
        return sum(_FLAGS[v] for v in {*text.split("+")} if v)
    seed, strength, flag = _int(o, "all_seed", -1, -1, 2 ** 31 - 1), _int(o, "all_strength", 0, 0, 100), flags("all_flags")
    for p in range(len(f.sub)):
        own, how = strength or _int(o, f"c{p}_strength", 0, 0, 100), flag or flags(f"c{p}_flags")
        if not own:
            continue
        if how & 10:
            raise ValueError("noise: the flags t and a go on from frame to frame")
        r, noise, j = _Random((seed if seed >= 0 else 123457) + p * 31415 & 0xffffffff), [], 0

        def rand(n):
            return int(n * r.get() / 4294967296.0)
        for _ in range(5120):
            part = (-1, 0, 1, 0)[j % 4]
            if how & 1:
                v = rand(own) - own // 2
                v = int(_cdiv(v, 2) + part * own * .25) if how & 16 else v
            else:
                while True:
                    x1, x2 = (2.0 * r.get() / 4294967296.0 - 1.0 for _ in range(2))
                    w = x1 * x1 + x2 * x2
                    if w < 1:
                        break
                y = x1 * math.sqrt(-2.0 * math.log(w) / w) * (own / math.sqrt(3.0))
                if how & 16:
                    y = y / 2 + part * own * .35
                v = int(min(max(f32(y), f32(-128)), f32(127)))
            noise.append(v)
            j += rand(6) != 0
        for _ in range(4096 * 3):
            r.get()
        f.on([p], "noise", noise=noise, shift=[r.get() & 1023 for _ in range(4096)])


def _gradfun(f, o):
    thresh = int(32768 / f32(_float(o, "strength", 1.2, .51, 64)))
    if thresh * 8191 >> 16 < 127:
        raise ValueError("gradfun: a strength above 32, for which the assembly's 16 bits are too few")
    r = min(max(_int(o, "radius", 16, 4, 32) + 1 & ~1, 4), 32)
    sw, sh = f.sub[-1]
    for p in range(len(f.sub)):
        f.on([p], "gradfun", radius=min(max(((r >> sw) + (r >> sh)) // 2 + 1 & ~1, 4), 32) if p else r, threshold=thresh)


def _varblur(fs, o):
    """The second input has the radius of each pixel."""
    _alike(fs)
    f = fs[0]
    least, most = _int(o, "min_r", 0, 0, 254), _int(o, "max_r", 8, 1, 255)
    for p in _planes(o, f):
        h, w = f.size(p)
        if min(w, h) < 2 or 255 * w * h >= 2 ** 30:
            raise ValueError(f"varblur: a plane of {w}x{h}")
        f.on([p], "varblur", others=fs[1:], least=least, most=max(most, least + 1))
    return f


def _guided(fs, o):
    _alike(fs)
    f, sub = fs[0], _int(o, "sub", 4, 2, 64)
    r, eps = _int(o, "radius", 3, 1, 20), float(f32(_float(o, "eps", .01, 0, 1)))
    if eps < 1e-4:
        raise ValueError("guided: eps below 0.0001, where rounding decides")
    if _choice(o, "mode", "basic", {"basic": 0, "fast": 1, "0": 0, "1": 1}):
        r = max(r // sub, 1)
    else:
        sub = 1
    if r > 6:
        raise ValueError(f"guided: a radius of {r}, a term for each of {(2 * r + 1) ** 2} pixels, whose order decides how the floats are rounded")
    for p in range(len(f.sub)):
        if _int(o, "planes", 1, 0, 15) >> p & 1:
            f.on([p], "guided", others=fs[1:], radius=r, sub=sub, eps=eps)
    return f


def _chromakey(f, o):
    rgb = colour(o.get("color", "black"))
    near, blend = _floats(o, ["similarity"], .01, .00001, 1) + _floats(o, ["blend"], 0, 0, 1)
    f.on([1, 2], "chromakey", out=[3], color=list(chroma_key(rgb, o)), key=[repr(near), repr(blend)], sub=list(f.sub[1]), size=[f.h, f.w])


def _haldclut(fs, o):
    f, g = fs
    how = interp3(o)
    if o.get("clut", "all") not in ("all", "1"):
        raise ValueError("haldclut: clut=first")
    side = min(g.w, g.h)
    level = round(side ** (1 / 3))
    if level ** 3 != side or not 2 <= level <= 16:
        raise ValueError(f"haldclut: a table of {g.w}x{g.h}")
    n = level * level
    f.flush()
    g.flush()
    packed = ("rgb24", "bgr24", *RGBA4)
    if (f.fmt in packed) != (g.fmt in packed):
        raise ValueError(f"haldclut would convert {g.fmt}")
    mine, other = _rgb(f), _rgb(g) if f.fmt in packed else [g.comps.index(c) for c in "gbr"]  # so ffmpeg takes the planes
    outs = [f._name() for _ in mine]
    f._node("haldclut", [f.names[p] for p in mine] + [g.names[p] for p in other], outs, points=n, **_between(n, [f32(1)] * 3, how, [1, n, n * n]))
    for p, name in zip(mine, outs):
        f.names[p] = name
    return f


def _geq(f, o):
    rgb = "lum_expr" not in o
    o = {{"red_expr": "r", "green_expr": "g", "blue_expr": "b", "alpha_expr": "a"}.get(k, k.removesuffix("_expr")): v for k, v in o.items()}
    if rgb and not {"r", "g", "b"} & set(o) or not rgb and {"r", "g", "b"} & set(o) or rgb and {"cb", "cr"} & set(o):
        raise ValueError("geq: an expression for the luma, or for a colour of RGB")
    if rgb != ("r" in f.comps):
        raise ValueError(f"geq would convert {f.fmt}")
    if rgb:
        text = [o.get(c, f"{c}(X,Y)") for c in "gbr"]
    else:
        text = [o["lum"], o.get("cb", o.get("cr", o["lum"])), o.get("cr", o.get("cb", o["lum"]))]
    text.append(o.get("a", "0"))  # meant to be 255, but the depth is not known yet when ffmpeg 6.1 writes it
    nearest = int(o.get("interpolation", "bilinear") in ("nearest", "n", "0"))
    if o.get("interpolation", "bilinear") not in ("nearest", "n", "0", "bilinear", "b", "1"):
        raise ValueError("geq: the interpolation")
    f.flush()
    outs = list(f.names)
    for p in range(len(f.sub)):
        if rgb and p < 3 and text[p] == f"{'gbr'[p]}(X,Y)" and nearest:
            continue
        h, w = f.size(p)
        outs[p] = f._name()
        f._node("geq", f.names, [outs[p]], expr=text[p], plane=p, rgb=int(rgb), nearest=nearest, last=int(f.like[4]), signs=int(f.like[5]), scale=[repr(w / f.w), repr(h / f.h)])
    f.names = outs


# --- colorspace

_D65, _C, _E, _DCI = (.3127, .3290), (.3100, .3160), None, (.3140, .3510)
_PRIMARIES = {
    "bt709": (_D65, (.640, .330), (.300, .600), (.150, .060)), "bt470m": (_C, (.670, .330), (.210, .710), (.140, .080)),
    "bt470bg": (_D65, (.640, .330), (.290, .600), (.150, .060)), "smpte170m": (_D65, (.630, .340), (.310, .595), (.155, .070)),
    "smpte240m": (_D65, (.630, .340), (.310, .595), (.155, .070)), "smpte428": (_E, (.735, .265), (.274, .718), (.167, .009)),
    "smpte431": (_DCI, (.680, .320), (.265, .690), (.150, .060)), "smpte432": (_D65, (.680, .320), (.265, .690), (.150, .060)),
    "film": (_C, (.681, .319), (.243, .692), (.145, .049)), "bt2020": (_D65, (.708, .292), (.170, .797), (.131, .046)),
    "jedec-p22": (_D65, (.630, .340), (.295, .605), (.155, .077)), "ebu3213": (_D65, (.630, .340), (.295, .605), (.155, .077)),
}
_709, _G22, _G28 = (1.099, .018, .45, 4.5), (1., 0., 1 / 2.2, 0.), (1., 0., 1 / 2.8, 0.)
_TRC = {"bt709": _709, "smpte170m": _709, "iec61966-2-4": _709, "xvycc": _709, "bt2020-10": _709, "bt470m": _G22, "gamma22": _G22, "bt470bg": _G28, "gamma28": _G28,
        "smpte240m": (1.1115, .0228, .45, 4.), "linear": (1., 0., 1., 0.), "srgb": (1.055, .0031308, 1 / 2.4, 12.92), "iec61966-2-1": (1.055, .0031308, 1 / 2.4, 12.92),
        "bt2020-12": (1.0993, .0181, .45, 4.5)}
_LUMA = {"fcc": (.30, .59, .11), "bt470bg": (.299, .587, .114), "smpte170m": (.299, .587, .114), "bt709": (.2126, .7152, .0722), "smpte240m": (.212, .701, .087),
         "bt2020nc": (.2627, .6780, .0593), "bt2020ncl": (.2627, .6780, .0593)}
_ALL = {"bt470m": ("smpte170m", "bt470m", "gamma22"), "bt470bg": ("bt470bg", "bt470bg", "gamma28"), "bt601-6-525": ("smpte170m", "smpte170m", "smpte170m"),
        "bt601-6-625": ("bt470bg", "bt470bg", "smpte170m"), "bt709": ("bt709", "bt709", "bt709"), "smpte170m": ("smpte170m", "smpte170m", "smpte170m"),
        "smpte240m": ("smpte240m", "smpte240m", "smpte240m"), "bt2020": ("bt2020nc", "bt2020", "bt2020-10")}
_ADAPT = {"bradford": ((.8951, .2664, -.1614), (-.7502, 1.7135, .0367), (.0389, -.0685, 1.0296)),
          "vonkries": ((.40024, .70760, -.08081), (-.22630, 1.16532, .04570), (0., 0., .91822))}


def _q(d):
    """AVR, and av_q2d of it."""
    return int(d * 100000 + .5) / 100000


def _inverse(m):
    (a, b, c), (d, e, f), (g, h, i) = m
    out = [[e * i - h * f, -(b * i - h * c), b * f - e * c], [-(d * i - g * f), a * i - g * c, -(a * f - d * c)], [d * h - g * e, -(a * h - g * b), a * e - d * b]]
    det = 1.0 / (a * out[0][0] + d * out[0][1] + g * out[0][2])
    return [[v * det for v in row] for row in out]


def _times(a, b):
    """ff_matrix_mul_3x3: b times a."""
    return [[b[m][0] * a[0][n] + b[m][1] * a[1][n] + b[m][2] * a[2][n] for n in range(3)] for m in range(3)]


def _white(p):
    return (1 / 3, 1 / 3) if p[0] is None else tuple(map(_q, p[0]))


def _to_xyz(p):
    rgb, (xw, yw) = [tuple(map(_q, c)) for c in p[1:]], _white(p)
    m = [[x / y for x, y in rgb], [1.0] * 3, [(1.0 - x - y) / y for x, y in rgb]]
    zw = 1.0 - xw - yw
    s = [r[0] * xw + r[1] * yw + r[2] * zw for r in _inverse(m)]
    return [[v * k for v, k in zip(row, s)] for row in m]


def _adapt(ma, src, dst):
    def cone(w):
        w = (*w, 1.0 - w[0] - w[1])
        return [r[0] * w[0] + r[1] * w[1] + r[2] * w[2] for r in ma]
    s, d = cone(src), cone(dst)
    return _times(_times(ma, [[d[i] / s[i] if i == j else 0.0 for j in range(3)] for i in range(3)]), _inverse(ma))


def _yuv_of(name):
    cr, cg, cb = map(_q, _LUMA[name])
    b, r = .5 / (cb - 1.0), .5 / (cr - 1.0)
    return [[cr, cg, cb], [b * cr, b * cg, .5], [.5, r * cg, r * cb]]


def _gamma(of, to):
    power = libm("pow", 2)
    alpha, beta, gamma, delta = of
    back, linear = [], []
    a2, b2, g2, d2 = to
    for n in range(32768):
        v = (n - 2048.0) / 28672.0
        d = -a2 * power(-v, g2) + (a2 - 1.0) if v <= -b2 else d2 * v if v < b2 else a2 * power(v, g2) - (a2 - 1.0)
        if v <= -beta * delta:
            k = -power((1.0 - alpha - v) * (1.0 / alpha), 1.0 / gamma)
        else:
            k = v * (1.0 / delta) if v < beta * delta else power((v + alpha - 1.0) * (1.0 / alpha), 1.0 / gamma)
        for t, x in ((back, d), (linear, k)):  # NaN: the lower 32 bits of the least int64 are 0
            t.append(0 if math.isnan(x) else min(max(round(x * 28672.0), -32768), 32767))
    return linear, back


_NAMES = ("space", "primaries", "trc")


def _colorspace(f, o):
    def side(i):
        many = _choice(o, i + "all", "unspecified", {"unspecified": (None,) * 3} | _ALL)
        got = [o.get(i + k, d) for k, d in zip(_NAMES, many)]
        for k, v, known in zip(_NAMES, got, (_LUMA, _PRIMARIES, _TRC)):
            if v not in known:
                raise ValueError(f"colorspace: {i}{k}={v}" if v else f"colorspace: say {i}all, or {i}{k}")
        return got
    (space, prim, trc), (space2, prim2, trc2) = side("i"), side("")
    ranges = dict.fromkeys(("tv", "mpeg"), 0) | dict.fromkeys(("pc", "jpeg"), 1)
    full = _choice(o, "irange", None, ranges | {None: int(bool(f.full))})
    full2 = _choice(o, "range", None, ranges | {None: int(bool(f.full))})
    fmt = o.get("format", f.fmt)
    if fmt not in ("yuv420p", "yuv422p", "yuv444p"):
        raise ValueError(f"colorspace: format={fmt}")
    if o.get("dither", "none") not in ("none", "0"):
        raise ValueError("colorspace: dither=fsb hands an error from pixel to pixel")
    if f.w % 2 or f.h % 2:
        raise ValueError(f"colorspace: {f.w}x{f.h}, whose last pixels ffmpeg makes with what is behind them in the memory")
    adapt = _choice(o, "wpadapt", "bradford", {"bradford": "bradford", "vonkries": "vonkries", "identity": None})
    fast = switch(o.get("fast", "0"))
    a, b, c, d = _PRIMARIES[prim], _PRIMARIES[prim2], _TRC[trc], _TRC[trc2]
    plain = fast or a == b and c == d
    to_rgb, to_yuv = _inverse(_yuv_of(space)), _yuv_of(space2)
    steps, steps2 = ([255, 255, 255] if v else [219, 224, 224] for v in (full, full2))
    zero = [0 if v else 16 for v in (full, full2)]
    planes = [0, 1, 2]
    if plain and fmt == f.fmt:
        if full != full2 or _LUMA[space] != _LUMA[space2]:
            m = _times(to_rgb, to_yuv)
            f.on(planes, "colorspace_yuv", matrix=[round(16384 * m[i][j] * steps2[i] * 256 / (steps[j] * 256)) for i in range(3) for j in range(3)], zero=zero)
    else:
        mix, linear, back = [], [], []
        if not plain:
            linear, back = _gamma(c, d)
            if a != b:
                here, there = _to_xyz(a), _inverse(_to_xyz(b))
                if adapt and _white(a) != _white(b):
                    here = _times(here, _adapt(_ADAPT[adapt], _white(a), _white(b)))
                mix = [round(16384.0 * v) for row in _times(here, there) for v in row]
        sub = vision_formats()[fmt][0]
        f.on(planes, "colorspace", to_rgb=[round(28672 * 128 * v / steps[j]) for row in to_rgb for j, v in enumerate(row)], linear=linear, mix=mix, back=back,
             to_yuv=[round((1 << 21) * steps2[i] * v / 28672) for i, row in enumerate(to_yuv) for v in row], zero=zero, sub=list(sub[1]))
        f._be(fmt, f.w, f.h)
    f.full = bool(full2) if "range" in o or f.full is not None else f.full
    f.matrix = "bt2020" if space2 == "bt2020ncl" else _SPACE[space2]


def vision_formats():
    import vision_ffmpeg  # which imports this module
    return vision_ffmpeg.FORMATS


def _same(f, o):
    """What only the program notices: whether a frame may be written to, or when it comes."""


_THREE = ["eof_action", "shortest", "repeatlast"]
_WARPED = ("gray", "yuv420p", "yuv444p", "gbrp", "gbrap", "rgb24", "bgr24", *RGBA4, "yuva420p", "yuva444p")
FILTERS = {
    "rotate": (_WARPED, ["angle/a", "out_w/ow", "out_h/oh", "fillcolor/c", "bilinear"], one(_rotate)),
    "shear": (_GBR, ["shx", "shy", "fillcolor/c", "interp"], one(_shear)),
    "lenscorrection": (_GBR, ["cx", "cy", "k1", "k2", "i", "fc"], one(_lenscorrection)),
    "perspective": (_GBR, [*(f"{k}{i}" for i in range(4) for k in "xy"), "interpolation", "sense", "eval"], one(_perspective)),
    "displace": ((*_GBR, "rgb24", "bgr24", *RGBA4), ["edge", *_THREE], _displace),
    "vignette": (("gray", *P4, "rgb24", "bgr24"), ["angle/a", "x0", "y0", "mode", "eval", "dither", "aspect"], one(_vignette)),
    "deband": (_GBR, ["1thr", "2thr", "3thr", "4thr", "range/r", "direction/d", "blur/b", "coupling/c"], one(_deband)),
    "noise": (_GBR[1:], [v for c in ("all", "c0", "c1", "c2", "c3") for v in (f"{c}_seed", f"{c}_strength/{c}s", f"{c}_flags/{c}f")], one(_noise)),
    "gradfun": (PLANAR, ["strength", "radius"], one(_gradfun)),
    "varblur": (_GBR, ["min_r", "max_r", "planes"], _varblur),
    "guided": (_GBR, ["radius", "eps", "mode", "sub", "guidance", "planes"], _guided),
    "chromakey": (YUVA, ["color", "similarity", "blend", "yuv"], one(_chromakey)),
    "haldclut": ((*RGBS, *RGBA4, "gbrap"), ["clut", "interp", *_THREE], _haldclut),
    "geq": (_GBR, ["lum_expr/lum", "cb_expr/cb", "cr_expr/cr", "alpha_expr/a", "red_expr/r", "green_expr/g", "blue_expr/b", "interpolation/i"], one(_geq)),
    "colorspace": (("yuv420p", "yuv422p", "yuv444p"), ["all", "space", "range", "primaries", "trc", "format", "fast", "dither", "wpadapt", "iall", "ispace", "irange", "iprimaries", "itrc"],
                   one(_colorspace)),
    "perms": ((*PLANAR, "rgb24", "bgr24", *ALPHA, "bgr0"), ["mode", "seed"], one(_same)),
    "fifo": ((*PLANAR, "rgb24", "bgr24", *ALPHA, "bgr0"), [], one(_same)),
}
