"""ffmpeg filters that take noise away, and v360: their options, as the operators of scripts/vision_filters_denoise.py and
scripts/vision_filters_360.py (scripts/vision_ffmpeg_filters.py has the other filters)."""
import math
import re

import numpy as np

from vision_ffmpeg_filters import P4, PLANAR, YUVA, _choice, _float, _int, _planes, f32, one
from vision_ffmpeg_text import switch
from vision_filters_360 import KERNELS
from vision_filters_key import libm


def _bitplanenoise(f, o):
    if not switch(o.get("filter", "0")):
        raise ValueError("bitplanenoise without filter=1 only measures")
    for p in range(len(f.sub)):
        if min(f.size(p)) < 2:
            raise ValueError(f"bitplanenoise: a plane of {f.size(p)}")
        f.on([p], "bitplanenoise", bit=_int(o, "bitplane", 1, 1, 16) - 1)


def _pp7(f, o):
    qp, mode = _int(o, "qp", 0, 0, 64), _choice(o, "mode", "medium", {"hard": 0, "soft": 1, "medium": 2, "0": 0, "1": 1, "2": 2})
    if not qp:
        raise ValueError("pp7 without qp: it is the decoder's, which the model does not see")
    for p in range(len(f.sub)):
        if min(f.size(p)) < 8:
            raise ValueError(f"pp7: a plane of {f.size(p)}")
        f.on([p], "pp7", qp=qp, mode=mode)


def _smartblur(f, o):
    luma = [_float(o, "luma_radius", 1, .1, 5), _float(o, "luma_strength", 1, -1, 1), _int(o, "luma_threshold", 0, -30, 30)]
    # a chroma option that is not given, or is below its range, is the luma one
    chroma = [_float(o, "chroma_radius", .1 - 1, .1 - 1, 5), _float(o, "chroma_strength", -2, -2, 1), _int(o, "chroma_threshold", -31, -31, 30)]
    chroma = [mine if mine >= least else theirs for mine, theirs, least in zip(chroma, luma, (.1, -1, -30))]
    for p in range(len(f.sub)):
        radius, strength, threshold = chroma if p else luma
        f.on([p], "smartblur", radius=radius, strength=strength, threshold=threshold)


def _sab(f, o):
    luma = [_float(o, "luma_radius", 1, .1, 4), _float(o, "luma_pre_filter_radius", 1, .1, 2), _float(o, "luma_strength", 1, .1, 100)]
    chroma = [_float(o, k, .1 - 1, .1 - 1, hi) for k, hi in (("chroma_radius", 4), ("chroma_pre_filter_radius", 2), ("chroma_strength", 100))]
    chroma = [mine if mine >= .1 else theirs for mine, theirs in zip(chroma, luma)]
    for p in range(len(f.sub)):
        radius, pre, strength = chroma if p else luma
        f.on([p], "sab", radius=radius, pre=pre, strength=strength)


def _logo_depth(mask, least):
    """convert_mask_to_strength_mask: for the pixels of the logo, how far the edge is, made a quarter greater."""
    d = (mask > least).astype(np.int64)
    n = 0
    while True:
        n += 1
        c = d[1:-1, 1:-1]
        grow = (c >= n) & (d[1:-1, 2:] >= n) & (d[1:-1, :-2] >= n) & (d[2:, 1:-1] >= n) & (d[:-2, 1:-1] >= n)
        if not grow.any():
            break
        c[grow] += 1
    d[1:-1, 1:-1] += d[1:-1, 1:-1] >> 2
    if d.max() > 255:
        raise ValueError("removelogo: the logo is too wide")
    return d


def _removelogo(f, o):
    """The mask is a file, which must be a binary PGM of the size of the frames."""
    path = o.get("filename")
    if not path:
        raise ValueError("removelogo: filename is mandatory")
    try:
        with open(path, "rb") as file:
            data = file.read()
    except OSError as e:
        raise ValueError(f"removelogo: {e}") from None
    m = re.match(rb"P5\s+(?:#[^\n]*\n\s*)*(\d+)\s+(\d+)\s+255\s", data)
    if not m or len(data) - m.end() < int(m[1]) * int(m[2]):
        raise ValueError("removelogo: the mask is read only from a binary PGM file with 255 levels")
    w, h = int(m[1]), int(m[2])
    if (w, h) != (f.w, f.h):
        raise ValueError(f"removelogo: a mask of {w}x{h} for frames of {f.w}x{f.h}")
    if w % 2 or h % 2:
        raise ValueError("removelogo: frames of an odd size, of which ffmpeg leaves chroma samples unwritten")
    full = _logo_depth(np.frombuffer(data, np.uint8, w * h, m.end()).reshape(h, w), 16)
    half = (full[0::2, 0::2] | full[0::2, 1::2] | full[1::2, 0::2] | full[1::2, 1::2]) != 0
    half = _logo_depth(half.astype(np.int64), 0)
    for p in range(3):
        f.on([p], "removelogo", depth=(half if p else full).ravel().tolist())


def _nlmeans(f, o):
    h = _float(o, "s", 1, 1, 30) * 10
    patch, reach = (_int(o, k, d, 0, 99) | 1 for k, d in (("p", 7), ("r", 15)))
    small = [_int(o, k, 0, 0, 99) for k in ("pc", "rc")]
    small = [(v | 1 if v else d) for v, d in zip(small, (patch, reach))]
    for p in range(len(f.sub)):
        n, r = (v // 2 for v in (small if p else (patch, reach)))
        if r > 7:
            raise ValueError(f"nlmeans: a research window of {2 * r + 1}, a term for each of {(2 * r + 1) ** 2} pixels, whose order decides how the floats are rounded")
        if r >= min(f.size(p)):
            raise ValueError(f"nlmeans: a research window of {2 * r + 1} on a plane of {f.size(p)}")
        if r:
            f.on([p], "nlmeans", h=repr(h), patch=n, reach=r)


def _vaguedenoiser(f, o):
    if _choice(o, "type", "universal", {"universal": 0, "bayes": 1, "0": 0, "1": 1}):
        raise ValueError("vaguedenoiser: type=bayes, whose threshold comes from sums over the frame")
    threshold, percent, steps = _float(o, "threshold", 2, 0, 1e6), _float(o, "percent", 85, 0, 100), _int(o, "nsteps", 6, 1, 32)
    if threshold < 1e-3:
        raise ValueError(f"vaguedenoiser: a threshold of {threshold:g}")
    planes, method = _planes(o, f), _choice(o, "method", "garrote", {"hard": 0, "soft": 1, "garrote": 2, "0": 0, "1": 1, "2": 2})
    # as often as the chroma can be halved, if any of it is filtered
    size = min(f.size(1 if len(f.sub) > 1 and _int(o, "planes", 15, 0, 15) & 6 else 0))
    steps = min(steps, max(1, min(15, math.ceil(math.log2(size)))) - 2)
    if steps < 1:
        raise ValueError(f"vaguedenoiser: planes of {size} rows or columns")
    for p in planes:
        f.on([p], "vaguedenoiser", threshold=float(f32(threshold)), method=method, steps=steps, percent=float(f32(percent)))


def _owdenoise(f, o):
    depth, strength = _int(o, "depth", 8, 8, 16), [_float(o, k, 1, 0, 1000) for k in ("luma_strength", "chroma_strength")]
    if strength[1] <= 0 and f.sub[1] != (0, 0):
        raise ValueError("owdenoise with chroma_strength=0: ffmpeg 6.1.1 copies as many columns and rows as the luma has, and aborts")
    for p in range(min(len(f.sub), 3)):
        if strength[p > 0] > 0:
            f.on([p], "owdenoise", depth=min(depth, int(math.log2(min(f.size(p))))), strength=repr(strength[p > 0]))


def _dctdnoiz(f, o):
    """Only with a block at every place: with steps between them ffmpeg's threads start their blocks at different rows."""
    sigma, overlap = _float(o, "sigma", 0, 0, 999), _int(o, "overlap", -1, -1, 15)
    if _int(o, "n", 3, 3, 4) != 3:
        raise ValueError("dctdnoiz: only blocks of 8 (n=3)")
    if overlap not in (-1, 7):
        raise ValueError("dctdnoiz: an overlap below 7, where what ffmpeg makes depends on the number of its threads")
    if o.get("expr"):
        raise ValueError("dctdnoiz: expr is not supported")
    if f.w < 8 or f.h < 14:
        raise ValueError("dctdnoiz needs 8 columns and 14 rows")
    f.on([f.comps.index(c) for c in "rgb"], "dctdnoiz", sigma=repr(sigma))


# --- v360

_NAMES = {"e": "e", "equirect": "e", "c3x2": "c3x2", "c6x1": "c6x1", "c1x6": "c1x6", "flat": "flat", "rectilinear": "flat", "gnomonic": "flat", "dfisheye": "dfisheye",
          "sg": "sg", "mercator": "mercator", "ball": "ball", "fisheye": "fisheye", "cylindrical": "cylindrical", "hequirect": "he", "he": "he"}
_INTERP = {"near": "near", "nearest": "near", "line": "line", "linear": "line", "lagrange9": "lagrange9", "cube": "cube", "cubic": "cube", "sp16": "sp16", "spline16": "sp16"}


def _c(name, *args):
    return float(libm(name, len(args), f32)(*(float(f32(a)) for a in args)))


def _fov(kind, d, w, h):
    """The fields of view across and down, from the one from corner to corner."""
    w, h, pi = f32(w), f32(h), math.pi
    d = f32(d)
    if kind == "e":
        return d, d * f32(.5)
    if kind == "sg":
        far = f32(.5) * f32(_c("hypotf", w, h))
        far = far / f32(_c("tanf", float(d) * pi / 720))
        return tuple(f32(float(f32(2) * f32(_c("atan2f", v * f32(.5), far)) * f32(360)) / pi) for v in (w, h))
    if kind == "dfisheye":
        far = f32(_c("hypotf", w * f32(.5), h))
        return f32(.5) * w / far * d, h / far * d
    if kind == "fisheye":
        far = f32(_c("hypotf", w, h))
        return w / far * d, h / far * d
    da, far = f32(_c("tanf", float(f32(.5) * min(d, f32(359))) * pi / 180)), f32(_c("hypotf", w, h))
    out = [f32(float(f32(_c("atan2f", da * v, far)) * f32(360)) / pi) for v in (w, h)]
    return tuple(v + f32(360) if v < 0 else v for v in out)


def _views(o, prefix, kind, w, h):
    fov = [f32(_float(o, prefix + k, 0, 0, 360)) for k in ("h_fov", "v_fov")]
    full = {"flat": (90, 45), "cylindrical": (90, 45)} | dict.fromkeys(("sg", "dfisheye", "fisheye"), (180, 180))
    fov = [f32(d) if v == 0 else v for v, d in zip(fov, full.get(kind, (360, 180)))]
    d = _float(o, prefix + "d_fov", 0, 0, 360)
    return _fov(kind, d, w, h) if d > 0 else fov


def _ranges(kind, fov, outer):
    """What the prepare_ functions make of the fields of view."""
    pi, (h, v) = math.pi, fov
    if kind == "e":
        r = [float(x) * pi / 360 for x in fov]
    elif kind == "sg":
        r = [_c("tanf", float(min(x, f32(359))) * pi / 720) for x in fov]
    elif kind == "flat":
        r = [_c("tanf", float(f32(.5) * x) * pi / 180) for x in fov]
    elif kind == "cylindrical":
        r = [pi * float(h) / 360, _c("tanf", float(f32(.5) * v) * pi / 180)]
    elif kind in ("fisheye", "dfisheye"):
        r = [x / f32(180 if outer or kind == "fisheye" else 360) for x in fov]
    else:
        r = [1, 1]
    if not all(math.isfinite(x) and x for x in r):
        raise ValueError(f"v360: a field of view of {h:g}x{v:g}")
    return [repr(float(f32(x))) for x in r]


def _faces(o, side):
    order, turn = o.get(f"{side}_forder", "rludfb"), o.get(f"{side}_frot", "000000")
    if sorted(order[:6]) != sorted("rludfb") or len(turn) < 6 or any(c not in "0123" for c in turn[:6]):
        raise ValueError(f"v360: {side}_forder={order} and {side}_frot={turn}")
    order = ["rludfb".index(c) for c in order[:6]]
    return (order if side == "out" else [order.index(i) for i in range(6)]) + [int(c) for c in turn[:6]]


def _sized(o, src, dst, w, h, transposed):
    """The size of the result: given, or so that the pixels of a sphere stay about as large."""
    wf, hf = {"c3x2": (f32(w) / f32(3) * f32(4), h), "c1x6": (f32(w) * f32(4), f32(h) / f32(3)), "c6x1": (f32(w) / f32(3) * f32(2), f32(h) * f32(2)),
              "fisheye": (w * 2, h), "cylindrical": (w, f32(h) * f32(2)), "he": (f32(w) * f32(2), h)}.get(src, (w, f32(h) / f32(2) if src in ("sg", "mercator", "ball") else h))
    wf, hf = f32(wf), f32(hf)
    wf, hf = {"c3x2": (wf / f32(4) * f32(3), hf), "c1x6": (wf / f32(4), hf * f32(3)), "c6x1": (wf / f32(2) * f32(3), hf / f32(2)), "fisheye": (wf * f32(.5), hf),
              "cylindrical": (wf, hf * f32(.5)), "he": (wf / f32(2), hf)}.get(dst, (wf, hf * f32(2) if dst in ("sg", "mercator", "ball") else hf))
    size = round(float(wf)), round(float(hf))
    own = [_int(o, k, 0, 0, 32767) for k in "wh"]
    if all(own):
        return own
    if any(own):
        given = [_float(o, k, 0, 0, 360) for k in ("h_fov", "v_fov")]
        if not (dst == "flat" and all(given) and _float(o, "d_fov", 0, 0, 360) == 0):
            raise ValueError("v360: w or h alone")
        t = [f32(_c("tanf", float(f32(v)) * math.pi / 360)) for v in given]
        return (own[0], int(f32(own[0]) / t[0] * t[1])) if own[0] else (int(f32(own[1]) / t[1] * t[0]), own[1])
    return size[::-1] if transposed else size


def _v360(f, o):
    src, dst = _choice(o, "input", "e", _NAMES), _choice(o, "output", "c3x2", _NAMES)
    if _choice(o, "out_stereo", "2d", {"2d": 0, "0": 0, "sbs": 1, "tb": 2, "1": 1, "2": 2}):
        raise ValueError("v360: out_stereo, for which ffmpeg 6.1.1 writes only one of the two pictures")
    if switch(o.get("alpha_mask", "0")):
        raise ValueError("v360: alpha_mask")
    stereo = _choice(o, "in_stereo", "2d", {"2d": 0, "0": 0, "sbs": 1, "tb": 2, "1": 1, "2": 2})
    iw, ih = f.w // (2 if stereo == 1 else 1), f.h // (2 if stereo == 2 else 1)
    flags = {k: int(switch(o.get(k, "0"))) for k in ("h_flip", "v_flip", "d_flip", "ih_flip", "iv_flip", "in_trans", "out_trans")}
    w, h = _sized(o, src, dst, iw, ih, flags["in_trans"] != flags["out_trans"])
    if min(w, h, iw, ih) < 1 or max(w, h, iw, ih) > 32767:
        raise ValueError(f"v360: from {iw}x{ih} to {w}x{h}")
    inner = _views(o, "i", src, iw, ih)
    turns = o.get("rorder", "ypr")[:3]
    if len(turns) < 3 or set(turns) - set("ypr"):
        turns = "ypr"
    a = {"from": src, "to": dst, "interp": _choice(o, "interp", "line", _INTERP), "range": _ranges(dst, _views(o, "", dst, w, h), True), "inner": _ranges(src, inner, False),
         "high": repr(float(inner[1])), "angles": [float(f32(_float(o, k, 0, -180, 180))) for k in ("yaw", "pitch", "roll")], "turns": turns,
         "shift": [float(f32(_float(o, k, 0, -1, 1))) for k in ("h_offset", "v_offset")], "flip": [flags[k] for k in ("h_flip", "v_flip", "d_flip")],
         "back": [flags["ih_flip"], flags["iv_flip"]], "transpose": [flags["in_trans"], flags["out_trans"]], "into": _faces(o, "in"), "outof": _faces(o, "out"),
         "fixed": [_int(o, k, 0, 0, 100) for k in ("fin_pad", "fout_pad")], "part": [float(f32(_float(o, k, 0, 0, .1))) for k in ("in_pad", "out_pad")]}
    for p, (sw, sh) in enumerate(f.sub):
        if stereo:
            f.lines[p].append(f"crop 0 0 {-(-ih >> sh)} {-(-iw >> sw)}")
        f.on([p], "v360", size=[-(-w >> sw), -(-h >> sh)], **a)
    f.w, f.h = w, h


assert set(_INTERP.values()) == set(KERNELS)
def hqdn3d_table(strength):
    """precalc_coefs of vf_hqdn3d.c, for 8 bits: 8192 numbers, for differences of -4096 to 4095 sixteenths of a byte."""
    gamma = math.log(.25) / math.log(1 - min(strength, 252) / 255 - .00001)
    table = []
    for i in range(-4096, 4096):
        f = (i * 32 + 15) / 512
        table.append(round(math.pow(max(0.0, 1 - abs(f) / 255), gamma) * 256 * f))
    if not all(-32768 <= v <= 32767 for v in table):
        raise ValueError(f"hqdn3d: a strength of {strength:g} makes a table that 16 bits do not hold")
    return table


def _hqdn3d(f, o):
    names = ("luma_spatial", "chroma_spatial", "luma_tmp", "chroma_tmp")
    ls, cs, lt, ct = (float(_float(o, k, 0, 0, 1.7976931348623157e308)) for k in names)
    ls = ls or 4.0
    cs = cs or 3.0 * ls / 4.0
    lt = lt or 6.0 * ls / 4.0
    ct = ct or lt * cs / ls
    for p in range(len(f.sub)):
        spatial, temporal = (hqdn3d_table(v) for v in ((cs, ct) if p else (ls, lt)))
        states = [f.state(f.size(p)) for _ in range(2)]
        f.flush()
        out = f._name()
        f._node("hqdn3d", [f.names[p], *(a for a, _ in states)], [out, *(b for _, b in states)], spatial=spatial, temporal=temporal)
        f.names[p] = out
    return f


FILTERS = {
    "hqdn3d": (P4, ["luma_spatial", "chroma_spatial", "luma_tmp", "chroma_tmp"], one(_hqdn3d)),
    "bitplanenoise": (PLANAR, ["bitplane", "filter"], one(_bitplanenoise)),
    "pp7": (PLANAR, ["qp", "mode"], one(_pp7)),
    "smartblur": (("gray", *P4), ["luma_radius/lr", "luma_strength/ls", "luma_threshold/lt", "chroma_radius/cr", "chroma_strength/cs",
                                  "chroma_threshold/ct"], one(_smartblur)),
    "sab": (("yuv420p", "yuv422p", "yuv444p"), ["luma_radius/lr", "luma_pre_filter_radius/lpfr", "luma_strength/ls", "chroma_radius/cr",
                                                "chroma_pre_filter_radius/cpfr", "chroma_strength/cs"], one(_sab)),
    "removelogo": (("yuv420p",), ["filename/f"], one(_removelogo)),
    "nlmeans": (PLANAR, ["s", "p", "pc", "r", "rc"], one(_nlmeans)),
    "vaguedenoiser": ((*PLANAR, *YUVA, "gbrap"), ["threshold", "method", "nsteps", "percent", "planes", "type"], one(_vaguedenoiser)),
    "dctdnoiz": (("rgb24", "bgr24", "gbrp"), ["sigma/s", "overlap", "expr/e", "n"], one(_dctdnoiz)),
    "owdenoise": ((*P4, *YUVA), ["depth", "luma_strength/ls", "chroma_strength/cs"], one(_owdenoise)),
    "v360": ((*PLANAR, *YUVA, "gbrap"), ["input", "output", "interp", "w", "h", "in_stereo", "out_stereo", "in_forder", "out_forder", "in_frot", "out_frot", "in_pad", "out_pad", "fin_pad", "fout_pad",
                                       "yaw", "pitch", "roll", "rorder", "h_fov", "v_fov", "d_fov", "h_flip", "v_flip", "d_flip", "ih_flip", "iv_flip", "in_trans", "out_trans",
                                       "ih_fov", "iv_fov", "id_fov", "h_offset", "v_offset", "alpha_mask"], one(_v360)),
}
