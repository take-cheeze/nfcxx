"""ffmpeg filters for frames with alpha, for stereoscopic pictures, for pictures of few colours, and more
(scripts/vision_ffmpeg_filters.py has the others): their options, as the operators of scripts/vision_filters_key.py."""
import numpy as np

from vision_ffmpeg_filters import ALPHA, P4, PLANAR, RGBA4, RGBS, YUVA, _alike, _choice, _float, _floats, _int, _planes, _read_rows, _rgb, colour, evaluate, f32, one, whole
from vision_ffmpeg_text import switch
from vision_filters_key import libm


def _libm(name, n=1):
    """A function of the C library on arrays of float32."""
    f = libm(name, n, f32)
    return lambda *a: np.array([f(*map(float, v)) for v in zip(*map(np.ravel, a))], dtype=f32)


def _chroma():
    """All (u, v) as float32, in the order of the tables."""
    u, v = np.mgrid[:256, :256]
    return u.ravel().astype(f32), v.ravel().astype(f32)


# --- alpha

def _alphaextract(f, o):
    p = f.comps.index("a")
    f.flush()
    name = f.names[p]
    f._be("gray", f.w, f.h)
    f.names = [name]


def _alphamerge(fs, o):
    f, g = fs
    if g.fmt != "gray" or f.comps.count("a") != 1:
        raise ValueError(f"the inputs are {f.fmt} and {g.fmt}, not one with alpha and a gray one")
    if (f.w, f.h) != (g.w, g.h):
        raise ValueError(f"the inputs are {f.w}x{f.h} and {g.w}x{g.h}")
    f.flush()
    g.flush()
    f.names[f.comps.index("a")] = g.names[0]
    return f


def _color_key(name):
    def filter(f, o):
        rgb = colour(o.get("color", "black"))[:3]
        near, blend = _floats(o, ["similarity"], .01, .00001, 1) + _floats(o, ["blend"], 0, 0, 1)
        n = np.arange(3 * 255 ** 2 + 1)
        diff = np.sqrt(n / (255. * 255. * 3.))
        with np.errstate(divide="ignore"):
            k = f32(1) / f32(blend)
        t = np.trunc(np.clip((diff - near) * float(k), 0, 1) * 255) if k < 10000 else np.where(diff > near, 255, 0)
        first = max(int(np.argmax(t > 0)) - 1, 0)
        last = int(np.argmax(t == 255)) if t[-1] == 255 else len(t) - 1
        if last - first >= 65536:
            raise ValueError(f"{name}: a blend of {blend:g}")
        f.on(_rgb(f), name, out=[f.comps.index("a")] if name == "colorkey" else None, color=list(rgb), table=[int(v) for v in t[first:last + 1]], first=first)
    return filter


def _lumakey(f, o):
    at, near, soft = (_float(o, k, d, 0, 1) for k, d in (("threshold", 0), ("tolerance", .01), ("softness", 0)))
    white, black = (min(max(int(v * 255), 0), 255) for v in (at + near, at - near))
    so = int(soft * 255)
    t = []
    for y in range(256):
        if black <= y <= white:
            t.append(0)
        elif black - so < y < white + so:
            t.append(255 - (y - black + so) * 255 // so if y < black else (y - white) * 255 // so)
        else:
            t.append(-1)
    f.on([0, 3], "lumakey", out=[3], alpha=t)


def _hsv(name):
    def filter(f, o):
        hue = f32(_float(o, "hue", 0, -360, 360))
        sat, val = (f32(v) for v in _floats(o, ["sat", "val"], 0, -1, 1))
        near, blend = _floats(o, ["similarity"], .01, .00001, 1) + _floats(o, ["blend"], 0, 0, 1)
        key = f32((1 if hue > 0 else -1) * np.pi * float(np.fmod(f32(526) - abs(hue), f32(360))) / 180.)
        u, v = (c - f32(127.5) for c in _chroma())
        if key < 0:
            angle = np.full(65536, -key, f32)
        else:
            angle = (_libm("atan2f", 2)(u, v).astype(float) + np.pi).astype(f32)
        s = np.sqrt((u * u + v * v) / (f32(127.5) * f32(127.5) * f32(2))) if sat >= 0 else np.full(65536, -sat, f32)
        y = f32(1) / f32(255) * np.arange(256).astype(f32) if val >= 0 else np.full(256, -val, f32)
        f.on([0, 1, 2], name, out=[3] if name == "hsvkey" else [1, 2], saturation=s.tolist(), hue=_libm("cosf")(abs(key) - angle).tolist(), value=y.tolist(),
             key=[float(abs(sat)), float(abs(val)), near, blend if blend > np.finfo(f32).tiny else 0.], shrink=list(f.sub[1]))
    return filter


def _despill(f, o):
    mix, expand = _floats(o, ["mix"], .5, 0, 1) + _floats(o, ["expand"], 0, 0, 1)
    alpha = int(switch(o.get("alpha", "0")))
    planes = _rgb(f)
    f.on(planes, "despill", out=planes + [f.comps.index("a")] * alpha, screen=_choice(o, "type", "green", {"green": 1, "blue": 2, "0": 1, "1": 2}), mix=mix,
         factor=float((f32(1) - f32(mix)) * (f32(1) - f32(expand))), scales=_floats(o, ["red"], 0, -100, 100) + _floats(o, ["green"], -1, -100, 100) + _floats(o, ["blue"], 0, -100, 100),
         brightness=_floats(o, ["brightness"], 0, -10, 10)[0], alpha=alpha)


# --- scalers for pictures of few colours

def _scaler(name, most):
    def filter(f, o):
        n = _int(o, "n", 3, 2, most)
        # as these filters read a pixel: the order in which hqx and xbr name the colours is that of a little-endian word
        planes = [f.comps.index(c) for c in {"hqx": "rgba", "xbr": "bgrx"}.get(name, f.comps)]
        f.on(planes, name, n=n)
        f.w, f.h = n * f.w, n * f.h
    return filter


# --- colours

def _monochrome(f, o):
    cb, cr, size, high = _floats(o, ["cb", "cr"], 0, -1, 1) + _floats(o, ["size"], 1, .1, 10) + _floats(o, ["high"], 0, 0, 1)
    i, half = f32(1) / f32(255), f32(.5)
    u, v = (c * i - half for c in _chroma())
    b, r, size = f32(cb) * half, f32(cr) * half, f32(1) / f32(size)
    near = _libm("expf")(-np.clip(((b - u) * (b - u) + (r - v) * (r - v)) * size, f32(0), f32(1)))
    y, beta = np.arange(256).astype(f32) * i, f32(.6)
    low, up = abs(y / beta - f32(1)), (f32(1) - y) / (f32(1) - beta)
    t = np.where(y < beta, f32(1) - low * low, up * up * (f32(3) - f32(2) * up))
    t = t + (f32(1) - t) * (f32(1) - f32(high))
    f.on([0, 1, 2], "monochrome", near=near.tolist(), level=y.tolist(), mix=t.tolist(), rest=((f32(1) - t) * y).tolist(), shrink=list(f.sub[1]))


def _chromanr(f, o):
    near = int(_float(o, "thres", 30, 1, 200))
    each = [int(_float(o, k, 200, 1, 200)) for k in ("threy", "threu", "threv")]
    size, step = ([_int(o, k + c, d, 1, most) for c in "wh"] for k, d, most in (("size", 5, 100), ("step", 1, 50)))
    if (2 * size[0] // step[0] + 1) * (2 * size[1] // step[1] + 1) > 1000:
        raise ValueError(f"chromanr: a window of {2 * size[0] + 1}x{2 * size[1] + 1} with steps of {step[0]} and {step[1]}")
    if min(each) < min(near, 200):
        raise ValueError("chromanr: threy, threu or threv below thres")
    far = _choice(o, "distance", "manhattan", {"manhattan": 0, "euclidean": 1, "0": 0, "1": 1})
    f.on([0, 1, 2], "chromanr", threshold=near ** 2 if far else near, euclidean=far, size=size, step=step, shrink=list(f.sub[1]))


def _yaepblur(f, o):
    r, planes, sigma = _int(o, "radius", 3, 0, 2 ** 31 - 1), _int(o, "planes", 1, 0, 15), _int(o, "sigma", 128, 1, 2 ** 31 - 1)
    r = min(r, (min(f.w, f.h) + 1) // 2)
    if r > 80 or sigma > 2 ** 22:  # sums of squares, and sigma times a pixel, in 32 bits
        raise ValueError(f"yaepblur: a radius of {r} and a sigma of {sigma}")
    for p in range(len(f.sub)):
        if planes >> p & 1 and r:
            f.on([p], "yaepblur", radius=r, sigma=sigma)


def interp3(o):
    return _choice(o, "interp", "tetrahedral", {n: n for n in _INTERP3} | {str(i): n for i, n in enumerate(_INTERP3)})


def _lut3d(f, o):
    how = interp3(o)
    if "file" in o:
        points, scale = _read_rows(o["file"], "3D", 2, 65)
        n = round(len(points) ** (1 / 3))
        points = points.reshape(n, n, n, 3).transpose(2, 1, 0, 3)
    else:
        n, scale = 32, [f32(1)] * 3
        c = np.arange(n).astype(f32) * f32(1. / (n - 1))
        points = np.stack(np.meshgrid(c, c, c, indexing="ij"), -1)
    f.on(_rgb(f), "lut3d", points=points.reshape(-1, 3).T.ravel().tolist(), **_between(n, scale, how, [n * n, n, 1]))


def _between(n, scale, how, by):
    """Between which of n points in each direction the 256 values are, for points that are numbered with the steps `by`."""
    top = f32(n - 1)
    v = np.arange(256).astype(f32) * (f32(1) / f32(255))
    x = np.stack([np.clip(v * (s * top), f32(0), top) for s in scale])
    at = np.trunc(x.astype(float) + (.5 if how == "nearest" else 0)).astype(int)
    by = np.reshape(by, (3, 1))
    return {"interp": how, "at": (at * by).ravel().tolist(), "part": (x - at.astype(f32)).ravel().tolist(), "step": ((np.minimum(at + 1, n - 1) - at) * by).ravel().tolist()}


_INTERP3 = ("nearest", "trilinear", "tetrahedral", "pyramid", "prism")


# --- edges, and parts of the frame

def _edgedetect(f, o):
    high, low = (int(_float(o, k, d, 0, 1) * 255. + .5) for k, d in (("high", 50 / 255), ("low", 20 / 255)))
    mode = _choice(o, "mode", "wires", {n: n for n in _EDGES} | {str(i): n for i, n in enumerate(_EDGES)})
    if low > high:
        raise ValueError("edgedetect: low is above high")
    if f.fmt not in {"wires": ("gray",), "colormix": ("gray", "gbrp"), "canny": ("gray", "gbrp", "yuv420p", "yuv422p", "yuv444p")}[mode]:
        raise ValueError(f"edgedetect=mode={mode} would convert {f.fmt}")
    names = o.get("planes", "y+u+v").split("+")
    if any(n not in "yuvrgb" or len(n) != 1 for n in names):
        raise ValueError(f"edgedetect: planes={o['planes']}")
    bits = {"y": 0, "u": 1, "v": 2, "g": 0, "b": 1, "r": 2}
    for p in {bits[n] for n in names if bits[n] < len(f.sub)}:
        f.on([p], "edgedetect", low=low, high=high, mix=int(mode == "colormix"))


_EDGES = ("wires", "colormix", "canny")


def _delogo(f, o):
    x, y, w, h = (whole(evaluate("delogo", o.get(k, "-1"), {}, ("x", "y", "w", "h", "n", "t")), k) for k in "xywh")
    if min(x, y) < 1 or min(w, h) < 1 or x + w >= f.w or y + h >= f.h:
        raise ValueError(f"delogo: {w}x{h} at {x},{y} in {f.w}x{f.h}, which needs a pixel around it")
    if not f.square:
        raise ValueError("delogo: after a filter for the shape of the pixels")
    x, y, w, h = x - 1, y - 1, w + 2, h + 2
    for p, (sx, sy) in enumerate(f.sub):
        pw, ph = f.size(p)[::-1]
        px, py = x >> sx, y >> sy
        lw, lh = -(-(w + x % (1 << sx)) >> sx), -(-(h + y % (1 << sy)) >> sy)
        f.on([p], "delogo", box=[px, py, min(px + lw, pw) - 1, min(py + lh, ph) - 1], show=int(switch(o.get("show", "0"))))


# --- what looks at the whole frame

def _maskfun(f, o):
    low, high, fill, total = (_int(o, k, d, 0, 65535) for k, d in (("low", 10), ("high", 10), ("fill", 0), ("sum", 10)))
    chosen = [int(p in _planes(o, f)) for p in range(len(f.sub))]
    pixels = sum(h * w for p in range(len(f.sub)) if chosen[p] for h, w in [f.size(p)])
    if 255 * sum(h * w for h, w in map(f.size, range(len(f.sub)))) >= 2 ** 30:
        raise ValueError(f"maskfun: the sum of a {f.w}x{f.h} frame needs more than 32 bits")
    limit = total * pixels
    f.on(range(len(f.sub)), "maskfun", low=low, high=high, fill=min(fill, 255), limit=limit if pixels and limit <= 255 * pixels else -1, chosen=chosen)


_MORPHS = ("erode", "dilate", "open", "close", "gradient", "tophat", "blackhat")


def _morpho(fs, o):
    """The second input is the element, of every frame anew."""
    _alike(fs, False)
    f, element = fs
    mode = _choice(o, "mode", "erode", {m: m for m in _MORPHS} | {str(i): m for i, m in enumerate(_MORPHS)})
    if o.get("structure", "all") not in ("all", "1"):
        raise ValueError("morpho: the element of the first frame only")
    for p in _planes({"planes": o.get("planes", "7")}, f):
        h, w = element.size(p)
        if h * w > 121:
            raise ValueError(f"morpho: an element of {w}x{h}")
        f.on([p], "morpho", others=[element], mode=mode)
    return f


def _normalize(f, o):
    if _int(o, "smoothing", 0, 0, 2 ** 28):
        raise ValueError("normalize: smoothing is over the frames before")
    black, white = (colour(o.get(k, d))[:3] for k, d in (("blackpt", "black"), ("whitept", "white")))
    mix = [_float(o, k, 1, 0, 1) for k in ("independence", "strength")]
    f.on(_rgb(f), "normalize", black=[v + (v & 1) for v in black], white=[v + (v & 1) for v in white], mix=mix)


# --- stereoscopic pictures: the arithmetic of config_output and filter_frame in vf_stereo3d.c

_GREY = (19595, 38470, 7471)
_NONE = (0, 0, 0)


def _of(*rows):
    """The rows for R, G and B: (what of the left picture, what of the right one)."""
    ones = {"r": (65536, 0, 0), "g": (0, 65536, 0), "b": (0, 0, 65536), "y": _GREY, " ": _NONE}
    return [ones[k] if side == s else _NONE for k, side in rows for s in "lr"]


_ANAGLYPH = {
    "arbg": _of("yl", " l", "yr"), "argg": _of("yl", "yr", " l"), "arcg": _of("yl", "yr", "yr"), "arch": _of("yl", "gr", "br"), "arcc": _of("rl", "gr", "br"),
    "agmg": _of("yr", "yl", "yr"), "agmh": _of("rr", "yl", "br"), "agmc": _of("rr", "gl", "br"), "aybg": _of("yr", "yr", "yl"), "aybh": _of("rr", "gr", "yl"),
    "aybc": _of("rr", "gr", "bl"),
    "arcd": [(29884, 32768, 11534), (-2818, -5767, -131), (-2621, -2490, -1049), (24773, 48103, -1180), (-983, -1376, -328), (-4719, -7406, 80347)],
    "agmd": [(-4063, -10354, -2556), (34669, 46203, 1573), (18612, 43778, 9372), (-1049, -983, -4260), (-983, -1769, 1376), (590, 4915, 61407)],
    "aybd": [(69599, -13435, 19595), (-1048, -8061, -1114), (-1704, 59507, 4456), (393, 4063, -1114), (-2490, -11338, 1442), (6160, 12124, 59703)],
}
_LAYOUTS = {k: k for k in ("sbsl", "sbsr", "abl", "abr", "irl", "irr", "icl", "icr")}
_LAYOUTS |= {"sbs2l": "sbs2l", "sbs2r": "sbs2r", "ab2l": "ab2l", "ab2r": "ab2r", "tbl": "abl", "tbr": "abr", "tb2l": "ab2l", "tb2r": "ab2r"}


def _stereo3d(f, o):
    have = _choice(o, "in", "sbsl", _LAYOUTS)
    want = _choice(o, "out", "arcd", _LAYOUTS | {k: k for k in ("ml", "mr", "chl", "chr", *_ANAGLYPH)})
    kind, right = have[:2], have[-1] == "r"  # right: the right eye's picture is the first
    if want in _ANAGLYPH and f.fmt not in ("rgb24", "bgr24"):
        raise ValueError(f"stereo3d would convert {f.fmt}")
    if kind == "ir" and want[:2] == "ch":
        raise ValueError(f"stereo3d={have}:{want} reads rows below the frame")
    w, h = f.w // (1 if kind in ("ab", "ir") else 2), f.h // (2 if kind in ("ab", "ir") else 1)
    odd = f.w % 2 and w != f.w or f.h % 2 and h != f.h
    if have == want and not odd:
        return
    if odd or w % (1 << max(s[0] for s in f.sub)) or h % (1 << max(s[1] for s in f.sub)):
        raise ValueError(f"stereo3d={have}:{want} of {f.w}x{f.h}")
    second, other = have[-1] == "r", want[-1] == "r"  # whether the left eye's picture is the second one; and whether it is to be
    first = second != other  # which of the two pictures is the first one of the result. Where that is not what the names say, ffmpeg is so
    if want in _ANAGLYPH:
        first = second
    elif want in ("ml", "mr") and kind == "ir":
        first = other
    elif kind == "ic" and want[:2] not in ("ch", "ml", "mr"):
        first = second if want[:2] == "ic" else other
    axis = 2 if kind in ("ab", "ir") else 3

    def view(k, p):
        """The name of the plane p of the first or of the second picture."""
        n = (h, w)[axis - 2] >> f.sub[p][3 - axis]
        g = f.fork()
        where = np.arange(n) * 2 + k if kind in ("ir", "ic") else np.arange(n) + k * n
        g.on([p], "pick", rows=where.tolist() if axis == 2 else [-1], cols=where.tolist() if axis == 3 else [-1])
        return g.names[p]
    two = [[view(k, p) for k in ((first,) if want in ("ml", "mr") else (first, not first))] for p in range(len(f.sub))]
    if want in _ANAGLYPH:
        out = [f._name() for _ in range(3)]
        f._node("anaglyph", [two[p][k] for k in (0, 1) for p in range(3)], out, matrix=[v for row in _ANAGLYPH[want] for v in row])
        f.names = [out["rgb".index(c)] for c in f.comps]
    else:
        name, more = {"m": ("", {}), "sb": ("hstack", {}), "ab": ("vstack", {}), "ir": ("interleave", {"axis": 2, "mean": 0}),
                      "ic": ("interleave", {"axis": 3, "mean": 0}), "ch": ("checkerboard", {})}["m" if want in ("ml", "mr") else want[:2]]
        f.names = [names[0] for names in two]
        for p, names in enumerate(two):
            if name:
                f.names[p] = f._name()
                f._node(name, names, [f.names[p]], **more)
        w, h = (2 * w if want[:2] in ("sb", "ic", "ch") else w), (2 * h if want[:2] in ("ab", "ir") else h)
    f.w, f.h = w, h


_KEYED = ["color", "similarity", "blend"]
_HSV = ["hue", "sat", "val", "similarity", "blend"]
FILTERS = {
    "alphaextract": (ALPHA, [], one(_alphaextract)),
    "alphamerge": ((*ALPHA, "gray"), ["eof_action", "shortest", "repeatlast"], _alphamerge),
    "colorkey": (RGBA4, _KEYED, one(_color_key("colorkey"))), "colorhold": (RGBA4, _KEYED, one(_color_key("colorhold"))),
    "lumakey": (YUVA, ["threshold", "tolerance", "softness"], one(_lumakey)),
    "hsvkey": (YUVA, _HSV, one(_hsv("hsvkey"))), "hsvhold": (("yuv420p", "yuv422p", "yuv444p", *YUVA), _HSV, one(_hsv("hsvhold"))),
    "despill": (RGBA4, ["type", "mix", "expand", "red", "green", "blue", "brightness", "alpha"], one(_despill)),
    "epx": (RGBA4, ["n"], one(_scaler("epx", 3))), "hqx": (("bgra",), ["n"], one(_scaler("hqx", 4))), "xbr": (("bgr0",), ["n"], one(_scaler("xbr", 4))),
    "monochrome": ((*P4, *YUVA), ["cb", "cr", "size", "high"], one(_monochrome)),
    "chromanr": ((*P4, *YUVA), ["thres", "sizew", "sizeh", "stepw", "steph", "threy", "threu", "threv", "distance"], one(_chromanr)),
    "yaepblur": ((*P4, *YUVA), ["radius/r", "planes/p", "sigma/s"], one(_yaepblur)),
    "edgedetect": (PLANAR, ["high", "low", "mode", "planes"], one(_edgedetect)),
    "maskfun": ((*P4, "gray", "yuva420p", "yuva444p", "gbrp", "gbrap"), ["low", "high", "planes", "fill", "sum"], one(_maskfun)),
    "normalize": ((*RGBS, *RGBA4, "gbrap"), ["blackpt", "whitept", "smoothing", "independence", "strength"], one(_normalize)),
    "morpho": ((*P4, "gray", "gbrp", "yuva420p", "yuva444p", "gbrap"), ["mode", "planes", "structure"], _morpho),
    "delogo": ((*P4, "gray", "yuva420p"), ["x", "y", "w", "h", "show"], one(_delogo)),
    "stereo3d": ((*P4, *RGBS, *RGBA4, *YUVA), ["in", "out"], one(_stereo3d)),
    "lut3d": ((*RGBS, *RGBA4, "gbrap"), ["file", "clut", "interp"], one(_lut3d)),
}
