"""ffmpeg's video sources (libavfilter/vsrc_testsrc.c of 6.1.1) whose picture does not change with time: a source is the same
planes on every frame, constants in the model.

    picture(name, args, fmt, size) -> ((w, h), [a plane for each component of the format], full, matrix, seconds or None)
"""
import ctypes
import fractions
import math
import types

import numpy as np

from vision_ffmpeg_text import colour, options, switch

_COMMON = ["size/s", "rate/r", "duration/d", "sar"]
# name -> (positional options, the formats it can draw in; a single one needs no format=... behind it)
_YUV = ("yuv420p", "yuv422p", "yuv440p", "yuv444p")
_RGB = ("rgba", "argb", "bgra", "abgr", "bgr24", "rgb24", "gbrp")
SOURCES = {
    "color": (["color/c", *_COMMON], ("gray", *_YUV, "yuva420p", "yuva422p", "yuva444p", *_RGB, "gbrap")),
    "smptebars": (_COMMON, _YUV), "smptehdbars": (_COMMON, _YUV), "pal75bars": (_COMMON, _YUV), "pal100bars": (_COMMON, _YUV),
    "rgbtestsrc": ([*_COMMON, "complement/co"], _RGB),
    "yuvtestsrc": (_COMMON, ("yuv444p",)),
    "haldclutsrc": (["level", "rate/r", "duration/d", "sar"], ("rgb24", "bgr24", "rgba", "bgra", "argb", "abgr", "gbrp", "gbrap")),
    "colorchart": (["rate/r", "duration/d", "sar", "patch_size", "preset"], ("gbrp",)),
    "zoneplate": ([*_COMMON, "precision", "xo", "yo", "to", "k0", "kx", "ky", "kt", "kxt", "kyt", "kxy", "kx2", "ky2", "kt2", "ku", "kv"], ("yuv444p",)),
}
# the most pixels of a picture: it is a constant of the C program
MOST = 1 << 20


def _int(o, key, default, lo=-2 ** 31, hi=2 ** 31 - 1):
    v = o.get(key, str(default))
    try:
        v = int(v)
    except ValueError:
        raise ValueError(f"{key}={v}: a whole number") from None
    if not lo <= v <= hi:
        raise ValueError(f"{key}={v}")
    return v


def rate(o):
    """The frame rate of a source, a fraction."""
    text = o.get("rate", "25")
    named = {"ntsc": "30000/1001", "pal": "25", "film": "24", "ntsc-film": "24000/1001"}
    try:
        r = fractions.Fraction(named.get(text, text))
    except (ValueError, ZeroDivisionError):
        raise ValueError(f"the rate {text}") from None
    if r <= 0:
        raise ValueError(f"the rate {text}")
    return r


def seconds(o):
    text = o.get("duration")
    if text is None or text == "-1":
        return None
    try:
        return float(text)
    except ValueError:
        raise ValueError(f"the duration {text}: in seconds") from None


def read(name, args):
    return options(name, args, SOURCES[name][0])


def _bar(planes, sub, color, x, y, w, h, size):
    """draw_bar of vsrc_testsrc.c, which fills one row of a bar of no height, too."""
    wide, high = size
    x, y = min(x, wide - 1), min(y, high - 1)
    w, h = max(min(w, wide - x), 0), max(min(h, high - y), 0)
    for p, plane in enumerate(planes):
        sw, sh = sub[p] if p in (1, 2) else (0, 0)
        px, pw, py, ph = x >> sw, -(-w >> sw), y >> sh, -(-h >> sh)
        plane[py:py + max(ph, 1), px:px + pw] = color[p]


def _align(x, bits):
    return (x + (1 << bits) - 1) >> bits << bits


_RAINBOW = [(180, 128, 128), (162, 44, 142), (131, 156, 44), (112, 72, 58), (84, 184, 198), (65, 100, 212), (35, 212, 114)]
_RAINBOW100 = [(235, 128, 128), (210, 16, 146), (170, 166, 16), (145, 54, 34), (106, 202, 222), (81, 90, 240), (41, 240, 110)]
_RAINBOWHD = [(180, 128, 128), (168, 44, 136), (145, 147, 44), (133, 63, 52), (63, 193, 204), (51, 109, 212), (28, 212, 120)]
_WOBNAIR = [(35, 212, 114), (19, 128, 128), (84, 184, 198), (19, 128, 128), (131, 156, 44), (19, 128, 128), (180, 128, 128)]


def _bars(name, planes, sub, size):
    w, h = size
    sw, sh = sub[1]

    def bar(color, x, y, bw, bh):
        _bar(planes, sub, color, x, y, bw, bh, size)
    if name in ("pal75bars", "pal100bars"):
        r_w = _align((w + 7) // 8, sw)
        colors = [(235, 128, 128), *_RAINBOW[1:]] if name == "pal75bars" else _RAINBOW100
        for i, c in enumerate([*colors, (16, 128, 128)]):
            bar(c, i * r_w, 0, r_w, h)
        return
    if name == "smptebars":
        r_w, r_h = _align((w + 6) // 7, sw), _align(h * 2 // 3, sh)
        w_h = _align(h * 3 // 4 - r_h, sh)
        p_w, p_h = _align(r_w * 5 // 4, sw), h - w_h - r_h
        for i in range(7):
            bar(_RAINBOW[i], i * r_w, 0, r_w, r_h)
            bar(_WOBNAIR[i], i * r_w, r_h, r_w, w_h)
        x, y = 0, r_h + w_h
        for c in ((57, 156, 97), (235, 128, 128), (44, 171, 147)):
            bar(c, x, y, p_w, p_h)
            x += p_w
        tmp = _align(5 * r_w - x, sw)
        bar((16, 128, 128), x, y, tmp, p_h)
        x += tmp
        tmp = _align(int(r_w / 3), sw)
        for c in ((7, 128, 128), (16, 128, 128), (24, 128, 128)):
            bar(c, x, y, tmp, p_h)
            x += tmp
        bar((16, 128, 128), x, y, w - x, p_h)
        return
    d_w, r_h = _align(w // 8, sw), _align(h * 7 // 12, sh)
    bar((104, 128, 128), 0, 0, d_w, r_h)
    x = d_w
    r_w = _align(((w + 3) // 4) * 3 // 7, sw)
    for i in range(7):
        bar(_RAINBOWHD[i], x, 0, r_w, r_h)
        x += r_w
    bar((104, 128, 128), x, 0, w - x, r_h)
    y, r_h = r_h, _align(h // 12, sh)
    bar((188, 154, 16), 0, y, d_w, r_h)
    x = d_w
    bar((57, 156, 97), x, y, r_w, r_h)
    x += r_w
    tmp = r_w * 6
    bar(_RAINBOWHD[0], x, y, tmp, r_h)
    x += tmp
    l_w = x
    bar((32, 240, 118), x, y, w - x, r_h)
    y += r_h
    bar((219, 16, 138), 0, y, d_w, r_h)
    x = d_w
    bar((44, 171, 147), x, y, r_w, r_h)
    x += r_w
    for i in range(0, tmp, 1 << sw):
        bar((i * 255 // tmp, 128, 128), x, y, 1 << sw, r_h)
        x += 1 << sw
    bar((63, 102, 240), x, y, w - x, r_h)
    y += r_h
    bar((49, 128, 128), 0, y, d_w, h - y)
    x = d_w
    for c, tmp in (((16, 128, 128), _align(r_w * 3 // 2, sw)), ((235, 128, 128), _align(r_w * 2, sw)), ((16, 128, 128), _align(r_w * 5 // 6, sw))):
        bar(c, x, y, tmp, h - y)
        x += tmp
    tmp = _align(r_w // 3, sw)
    for c in ((12, 128, 128), (16, 128, 128), (20, 128, 128), (16, 128, 128), (25, 128, 128)):
        bar(c, x, y, tmp, h - y)
        x += tmp
    r_w = l_w - x
    bar((16, 128, 128), x, y, r_w, h - y)
    x += r_w
    bar((49, 128, 128), x, y, w - x, h - y)


_REFERENCE = """115 82 68 194 150 130 98 122 157 87 108 67 133 128 177 103 189 170 214 126 44 80 91 166 193 90 99 94 60 108 157 188 64
224 163 46 56 61 150 70 148 73 175 54 60 231 199 31 187 86 149 8 133 161 243 243 242 200 200 200 160 160 160 122 122 121 85 85 85 52 52 52"""
_SKINTONES = """54 38 43 105 43 42 147 43 43 77 41 42 134 43 41 201 134 118 59 41 41 192 103 76 208 156 141 152 82 61 162 132 118
212 171 150 205 91 31 164 100 55 204 136 95 178 142 116 210 152 108 217 167 131 206 166 126 208 163 97 245 180 0 212 184 125
179 165 150 196 184 105"""


def _zoneplate(o, size):
    w, h = size
    bits = _int(o, "precision", 10, 4, 16)
    k = {n: _int(o, n, 0) for n in ("xo", "yo", "to", "k0", "kx", "ky", "kt", "kxt", "kyt", "kxy", "kx2", "ky2", "kt2", "ku", "kv")}
    if any(k[n] for n in ("kt", "kxt", "kyt", "kt2")):
        raise ValueError("a phase that changes with time")
    if w < 2:
        raise ValueError("a width of 1")
    libm = ctypes.CDLL("libm.so.6")
    libm.sinf.restype, libm.sinf.argtypes = ctypes.c_float, [ctypes.c_float]
    libm.lrintf.restype, libm.lrintf.argtypes = ctypes.c_long, [ctypes.c_float]
    n = 1 << bits
    half = np.float32(.5)
    lut = np.array([libm.lrintf(np.float32(255) * (half + half * np.float32(libm.sinf(2 * math.pi * i / n)))) for i in range(n)], np.uint8)

    def wrap(v):
        return (v + 2 ** 31) % 2 ** 32 - 2 ** 31
    i = np.arange(w, dtype=np.int64)
    j = np.arange(h, dtype=np.int64)[:, None]
    x, y = i - w // 2 - k["xo"], j - h // 2 - k["yo"]
    akx, aky = wrap(k["kx"] * (i + 1)), wrap(k["ky"] * (j + 1))
    akxy = wrap(wrap(k["kxy"] * y * (0xffff // (w // 2))) * (x + 1))
    ky2 = wrap(k["ky2"] * y * y)
    nky2 = wrap(np.sign(ky2) * (np.abs(ky2) // h))
    phase = wrap(k["k0"] + akx + aky + (akxy >> 16) + (wrap(k["kx2"] * x * x * (0xffff // w)) >> 16) + nky2)
    return [lut[wrap(phase + add) & (n - 1)] for add in (0, k["ku"], k["kv"])]


def picture(name, args, fmt, layout, size):
    """fmt: the format that the graph wants; layout: vision_ffmpeg.FORMATS[fmt]; size: the parser of the sizes of the command line."""
    o = read(name, args)
    rate(o)
    if o.get("sar", "1") not in ("1", "1/1", "1:1"):
        raise ValueError("a sample aspect ratio")
    sub, comps = layout[:2]
    if name == "haldclutsrc":
        level = _int(o, "level", 6, 2, 16)
        w = h = level ** 3
    elif name == "colorchart":
        pw, ph = size(o.get("patch_size", "64x64"))
        if pw != ph:  # the rectangles are pw x pw in a frame of 4 * ph rows
            raise ValueError("patches that are not square")
        w, h = 6 * pw, 4 * ph
    else:
        w, h = size(o.get("size", "320x240"))
    full = matrix = None
    if name == "color":
        sw, sh = map(max, zip(*sub))
        w, h = w >> sw << sw, h >> sh << sh
    if w * h > MOST:
        raise ValueError(f"a source of {w}x{h} pixels")
    if not w or not h:
        raise ValueError("an empty picture")

    def plane(p):
        sw, sh = sub[p]
        return np.zeros((-(-h >> sh), -(-w >> sw)), np.uint8)
    planes = [plane(p) for p in range(len(sub))]
    if name == "color":
        import vision_ffmpeg_filters  # which imports this module
        layout = types.SimpleNamespace(comps=comps, sub=sub)
        for p, v in zip(planes, vision_ffmpeg_filters.fill(layout, colour(o.get("color", "black")))):
            p[:] = v
    elif name in ("smptebars", "smptehdbars", "pal75bars", "pal100bars"):
        _bars(name, planes, sub, (w, h))
        matrix = "bt709" if name == "smptehdbars" else "bt601"
        full = False if name.startswith("pal") else None
    elif name == "rgbtestsrc":
        c = (256 * np.arange(w) // w).astype(np.uint8)[None, :]
        y = np.arange(h)[:, None]
        if switch(o.get("complement", "0")):
            part = np.minimum(6 * y // h, 5)
            want = {"r": (0, 3, 5), "g": (1, 2, 5), "b": (1, 3, 4)}
        else:
            part = np.minimum(3 * y // h, 2)
            want = {"r": (0,), "g": (1,), "b": (2,)}
        for p, comp in zip(planes, comps):
            p[:] = 255 if comp == "a" else np.where(np.isin(part, want[comp]), c, 0)
    elif name == "yuvtestsrc":
        third = h // 3
        c = (256 * np.arange(w) // w).astype(np.uint8)
        for p in planes:
            p[:] = 128
        planes[0][:third], planes[1][third:2 * third], planes[2][2 * third:] = c, c, c
    elif name == "haldclutsrc":
        n = level * level
        scale = np.float32(255) / np.float32(n - 1)
        v = np.clip((np.arange(n, dtype=np.float32) * scale).astype(np.int64), 0, 255).astype(np.uint8)
        at = np.arange(n ** 3)
        for p, comp in zip(planes, comps):
            p[:] = 255 if comp == "a" else v[at // {"r": 1, "g": n, "b": n * n}[comp] % n].reshape(h, w)
    elif name == "colorchart":
        preset = {"reference": 0, "0": 0, "skintones": 1, "1": 1}.get(o.get("preset", "0"))
        if preset is None:
            raise ValueError(f"preset={o['preset']}")
        table = np.array((_SKINTONES if preset else _REFERENCE).split(), np.uint8).reshape(4, 6, 3)
        for p, comp in zip(planes, comps):
            p[:] = np.repeat(np.repeat(table[:, :, "rgb".index(comp)], pw, 0), pw, 1)
    else:
        planes, full = _zoneplate(o, (w, h)), True
    return (w, h), planes, full, matrix, seconds(o)
