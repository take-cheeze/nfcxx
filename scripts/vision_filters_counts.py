"""ffmpeg's filters that count the pixels of each value: histeq, midequalizer, histogram, waveform and vectorscope, after the
C of 6.1.1. The counts are Ints.counts, a row of numbers; a picture of them looks each of its pixels up in it."""
import math

import numpy as np

from vision_filters_key import _spread, _whole_plane


def _counts(g, v, bins=256):
    c = g.counts(v, bins)
    c.hi = v.h * v.w
    return c


def _sums(g, v):
    """For each value, how many pixels have at most that."""
    return g.clamp(g.cumsum(_counts(g, v), 3), 0, v.h * v.w)  # no more than all: said for the range


def _numbers(g, values):
    return g.cols(np.asarray(values), 1)


def _wrapped(g, product, low):
    """The low byte of (2^32 + product) / low, for product < 0 and low of 1..255."""
    whole, rest = (g.taken(_numbers(g, [f(2 ** 32, max(k, 1)) for k in range(256)]), low)
                   for f in (lambda a, k: a // k % 256, lambda a, k: a % k))
    less = g.sub(g.clamp(g.mul(product, -1), 0, -product.lo), rest)  # -product - rest, rounded up to a multiple of low
    up = g.add(less, g.add(low, -1))  # not negative: rest is below low
    q = g.add(g.sub(whole, g.over(g.clamp(up, 0, up.hi), low)), 256 * (1 - product.lo // 256))
    return g.clamp(g.sub(q, g.mul(g.shr(q, 8), 256)))  # 0..255 already: said for the range


def _histeq(g, planes, a):
    """vf_histeq.c. planes: R, G, B and, of a packed format with four, the fourth, which is left with the luma."""
    r, gr, b = planes[:3]
    n = r.h * r.w
    if n * a["intensity"] >= 2 ** 31:
        raise ValueError("histeq: the frame is too large")
    luma = g.shr(g.sum([(r, 55), (gr, 182), (b, 19)]), 8)
    lut = g.div(g.mul(_sums(g, luma), a["intensity"]), n)
    strength, x = a["strength"], np.arange(256)
    linear = np.sign(255 - strength) * (np.abs(255 - strength) * x // 255)  # C rounds towards 0
    lut = g.add(g.div(g.mul(lut, strength), 255), _numbers(g, linear))
    at = g.taken(lut, luma)  # lut in the C
    top = g.max(g.max(r, gr), b)
    low = g.clamp(luma, 1, 255)
    over = g.sub(g.mul(top, at), g.mul(low, 256))  # (top * lut) / luma > 255, in int
    top = g.clamp(top, 1, 255)
    out = []
    for c in (r, gr, b):
        clipped = g.over(g.mul(c, 255), top, most=255)
        product = g.mul(c, at)
        scaled = g.over(g.clamp(product, 0, 65535), low, most=255)
        if at.lo < 0:  # then c * lut wraps, as c is unsigned, and the byte stored is the low one of the quotient
            scaled = g.where("Greater", g.mul(product, -1), 0, _wrapped(g, product, low), scaled)
        out.append(g.where("Equal", luma, 0, 0, g.where("Greater", over, -1, clipped, scaled)))
    return out + [luma for _ in planes[3:]]


def _midequalizer(g, planes, a):
    """vf_midequalizer.c, of one plane and the same of the other video: halfway between a value and the one that the other
    video has as often below it."""
    v, other = planes
    one, two = _sums(g, v), _sums(g, other)
    at = _numbers(g, np.zeros(256, int))
    for step in (128, 64, 32, 16, 8, 4, 2, 1):  # how many of `two` are below, up to 255
        at = g.where("Greater", one, g.taken(two, g.add(at, step - 1)), g.add(at, step), at)
    at = g.where("Greater", one, g.taken(two, at), g.add(at, 1), at)
    table = g.clamp(g.shr(g.add(_numbers(g, np.arange(256)), at), 1))
    return [g.taken(table, v)]


def _join(g, images, beside):
    if len(images) == 1:
        return images[0]
    if beside:
        return g.beside(*images)
    out = images[0]
    for v in images[1:]:
        out = g.stack(out, v)
    return out


def _histogram(g, planes, a):
    """vf_histogram.c with linear levels: for each shown component its columns, and below them a scale of its values."""
    level, scale, display = a["level"], a["scale"], a["display"]  # display: 0 overlay, 1 parade, 2 stack
    fg, bg, mid = a["fg"], a["bg"], a["mid"]  # fg, bg: a colour for each plane, one after the other
    y = g.rows(np.arange(level), 256)
    x = g.cols(np.arange(256), level)
    ramp = g.cols(np.arange(256), scale)
    tops = []
    for p in a["order"]:
        v = planes[p]
        n = v.h * v.w
        if n * (level + 1) >= 2 ** 31:
            raise ValueError("histogram: the frame is too large")
        c = _counts(g, v)
        most = _spread(g, _whole_plane(g, c, "max"), c)
        most = g.clamp(most, 1, n)
        up = g.over(g.add(g.mul(c, level), g.add(most, -1)), most, most=level)
        tops.append(g.taken(g.add(g.mul(up, -1), level), x))
    out = []
    for l in range(3):
        if display == 0:
            top = g.flat(level, 256, bg[l])
            for p, t in zip(a["order"], tops):
                if p == l:
                    top = g.where("Greater", t, y, top, 255)
            p = a["order"][-1]
            out.append(g.stack(top, ramp if p == l else g.flat(scale, 256, mid)))
        else:
            parts = [g.stack(g.where("Greater", t, y, g.flat(level, 256, bg[3 * p + l]), fg[3 * p + l]),
                             ramp if p == l else g.flat(scale, 256, mid)) for p, t in zip(a["order"], tops)]
            out.append(_join(g, parts, display == 1))
    return out


def _waveform(g, planes, a):
    """vf_waveform.c, lowpass: for each column (or row) of a component, how often each value is in it, as a brightness."""
    w, h, row, display = a["w"], a["h"], a["row"], a["display"]  # display: 0 overlay, 1 stack, 2 parade
    level = np.arange(255, -1, -1) if a["mirror"] else np.arange(256)
    bg = a["bg"]
    hists = []
    for p in a["order"]:
        v = planes[p]
        sw, sh = int(v.w < w), int(v.h < h)
        if v.w << sw != w or v.h << sh != h:
            raise ValueError("waveform: an odd size with subsampled chroma")
        if row:
            c = _counts(g, g.add(g.rows(np.arange(v.h) * 256, v.w), v), 256 * v.h)
            got = g.taken(c, g.add(g.rows((np.arange(h) >> sh) * 256, 256), g.cols(level, h)))
            got = g.clamp(got, 0, v.w)  # no more than all: said for the range, in the model too
        else:
            c = _counts(g, g.add(g.mul(v, v.w), g.cols(np.arange(v.w), v.h)), 256 * v.w)
            got = g.taken(c, g.add(g.rows(level * v.w, w), g.cols(np.arange(w) >> sw, 256)))
            got = g.clamp(got, 0, v.h)
        base = bg[p] if display == 0 else 0
        hists.append(g.clamp(g.add(g.mul(got, a["intensity"]), base)))
    size = hists[0].size
    beside = (display == 1) == bool(row)  # a stack of columns is one above the other, a stack of rows side by side
    out = []
    for q in range(len(bg)):
        if display == 0:
            out.append(hists[a["order"].index(q)] if q in a["order"] else g.flat(*size, bg[q]))
        elif a["rgb"]:
            out.append(_join(g, [s if p == q else g.flat(*size, 0) for p, s in zip(a["order"], hists)], beside))
        elif q == 0:
            out.append(_join(g, hists, beside))
        else:  # the tint, which is the chroma's background too
            n = len(hists)
            out.append(g.flat(size[0] * (1 if beside else n), size[1] * (n if beside else 1), 127))
    return out


def _vectorscope(g, planes, a):
    """vf_vectorscope.c: how often each pair of the values of two components is in the frame, at that place of 256x256, the
    second one upwards. mode: tint (the default, also gray), color, color2, color3, color5."""
    x, y, mode, rgb = a["x"], a["y"], a["mode"], a["rgb"]
    pd = 3 - x - y
    u, v = planes[x], planes[y]
    if u.size != v.size:
        raise ValueError("vectorscope: components of two sizes")
    c = _counts(g, g.add(g.mul(v, 256), u), 65536)
    col = g.cols(np.arange(256), 256)
    up = g.rows(np.arange(255, -1, -1), 256)  # the row of ffmpeg's picture before it is turned over
    n = g.taken(c, g.add(g.mul(up, 256), col))
    seen = g.clamp(g.mul(n, a["intensity"]))
    bg = [0, 0, 0] if rgb else [0, 128, 128]
    out = [None] * 3
    if mode == "tint":
        out[pd] = seen
        for k in (x, y):
            out[k] = seen if rgb else g.where("Greater", seen, 0, 127, 128)
    elif mode in ("color", "color5"):
        if mode == "color":
            empty = 128
        else:
            i, j = np.mgrid[255:-1:-1, :256]
            empty = g.plane((128 * math.sqrt(2) - np.hypot(i - 128, j - 128)).astype(int) & 255)
        out[pd] = g.where("Greater", seen, 0, seen, empty)
        out[x] = g.where("Greater", seen, 0, bg[x], col)
        out[y] = g.where("Greater", seen, 0, bg[y], up)
    else:
        if mode == "color2":
            i, j = np.mgrid[255:-1:-1, :256]
            what = np.minimum(i + j, 255) if rgb else (np.abs(128 - j) + np.abs(128 - i)) & 255
            out[pd] = g.where("Greater", n, 0, g.plane(what), 0)
        else:
            out[pd] = seen
        out[x] = g.where("Greater", n, 0, col, bg[x])
        out[y] = g.where("Greater", n, 0, up, bg[y])
    return out


def _thistogram(g, planes, a):
    """vf_histogram.c as thistogram. The frame's planes, then the picture so far and the column of the next frame + 1 as a low and
    a high byte, all answered again behind the picture: at the column of this frame, 255 at the top to 0, how often each value
    is in a component, in float32, the most frequent one being 255 and none 0 (128 in U and V). It goes into the plane of the component alone."""
    planes, state = planes[:-5], planes[-5:]
    width, display, slide = a["width"], a["display"], a["slide"]  # display: 0 overlay, 1 parade, 2 stack; slide: see _thistogram
    n = len(a["order"])
    w, h = width * (n if display == 1 else 1), 256 * (n if display == 2 else 1)
    seen = g.add(state[3], g.mul(state[4], 256))
    x = g.clamp(g.add(seen, -1), 0, 65535)
    there = g.taken(seen, g.flat(h, w, 0))
    out = [g.where("Greater", there, 0, state[p], g.flat(h, w, a["bg"][p])) for p in range(3)]
    at = g.taken(g.clamp(x, 0, width - 1), g.flat(h, w, 0))  # 1x1 spread over the picture
    if slide == 2:
        at = g.flat(h, w, 0)
    for m, p in enumerate(a["order"]):
        c = _counts(g, planes[p])
        most = g.clamp(_spread(g, _whole_plane(g, c, "max"), c), 1, planes[p].h * planes[p].w)
        if planes[p].h * planes[p].w * 255 >= 2 ** 31:
            raise ValueError("thistogram: the frame is too large")
        start = a["start"][p]  # U and V begin at the middle
        value = g.clamp(g.add((g.real(g.mul(c, 255 - start)) / g.real(most)).lrint(), start), 0, 255)
        top, left = 256 * m * (display == 2), width * m * (display == 1)
        if slide == 2:
            out[p] = g.beside(g.pick(out[p], 3, range(1, w)), g.pick(out[p], 3, [w - 1])) if w > 1 else out[p]
            left = w - 1
        elif slide == 3:
            out[p] = g.beside(g.pick(out[p], 3, [0]), g.pick(out[p], 3, range(w - 1))) if w > 1 else out[p]
        rows = np.arange(h)
        column = g.taken(value, g.rows(np.clip(255 - (rows - top), 0, 255), w))
        here = g.where("Equal", g.sub(g.cols(np.arange(w) - left, h), at) if slide < 2 else g.cols(np.arange(w) - left, h), 0, column, out[p])
        out[p] = g.where("Greater", g.rows(((rows >= top) & (rows < top + 256)).astype(int), w), 0, here, out[p])
    following = g.add(x, 1)
    following = g.where("Greater", following, width - 1, 0, following)
    stored = g.add(following, 1)
    if slide == 0:  # a new picture after the last column
        stored = g.where("Greater", following, 0, stored, 0)
    high = g.shr(stored, 8)
    return [*out, *out, g.clamp(g.sub(stored, g.mul(high, 256))), g.clamp(high)]


WRITTEN = {
    "histeq": (("strength", "intensity"), _histeq),
    "midequalizer": ((), _midequalizer),
    "histogram": (("level", "scale", "display", "order", "fg", "bg", "mid"), _histogram),
    "waveform": (("w", "h", "row", "display", "mirror", "intensity", "order", "bg", "rgb"), _waveform),
    "vectorscope": (("x", "y", "mode", "intensity", "rgb"), _vectorscope),
    "thistogram": (("width", "display", "slide", "order", "bg", "start"), _thistogram),
}
