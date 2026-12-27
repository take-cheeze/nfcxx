"""The options of the filters of scripts/vision_filters_counts.py. FILTERS is as in scripts/vision_ffmpeg_filters.py."""
from vision_ffmpeg_filters import RGBS, _alike, _choice, _float, _int, _planes, one
from vision_ffmpeg_text import switch

PACKED_RGB = ("rgb24", "bgr24", "argb", "rgba", "abgr", "bgra")
SHOWN = ("yuv420p", "yuv422p", "yuv444p", "gray", "gbrp")


def _f32(o, key, default):
    import numpy as np
    return np.float32(_float(o, key, default, 0, 1))


def _histeq(f, o):
    _choice(o, "antibanding", "none", {"none": 0, "0": 0})  # weak and strong draw numbers one after the other
    planes = [f.comps.index(c) for c in "rgb"] + ([f.comps.index("a")] if "a" in f.comps else [])
    if "x" in f.comps:
        raise ValueError("histeq: the fourth byte of " + f.fmt)
    f.on(planes, "histeq", strength=int(_f32(o, "strength", .2) * 1000), intensity=int(_f32(o, "intensity", .21) * 1000))


def _midequalizer(fs, o):
    _alike(fs)
    f = fs[0]
    if f.w * f.h > 2 ** 24:
        raise ValueError("midequalizer: more than 2^24 pixels, which ffmpeg counts in float")
    for p in _planes(o, f):
        f.on([p], "midequalizer", others=fs[1:])
    return f


def _replace(f, name, fmt, size, **attrs):
    """A filter that makes a picture of its own from all planes of the frame."""
    f.flush()
    outs = [f._name() for _ in range(1 if fmt == "gray" else 3)]
    f._node(name, f.names, outs, **attrs)
    f.names = outs
    f._be(fmt, *size)


def _components(f, bits):
    """The planes of the chosen components, which are Y U V or R G B."""
    comps = "rgb" if "r" in f.comps else "y" if f.fmt == "gray" else "yuv"
    order = [0 if f.fmt == "gray" else f.comps.index(c) for k, c in enumerate(comps) if bits >> k & 1]
    if not order:
        raise ValueError("no component is shown")
    return order


def _out_format(f):
    return "gbrp" if "r" in f.comps else "yuv444p"


def _waveform(f, o):
    _choice(o, "filter", "lowpass", {"lowpass": 0, "0": 0})
    _choice(o, "envelope", "none", {"none": 0, "0": 0})
    _choice(o, "graticule", "none", {"none": 0, "0": 0})
    _choice(o, "fitmode", "none", {"none": 0, "0": 0, "size": 1, "1": 1})  # only the shape of a pixel
    if "tint0" in o or "tint1" in o:
        raise ValueError("waveform: tint0 and tint1 are not supported")
    row = _choice(o, "mode", "column", {"row": 1, "0": 1, "column": 0, "1": 0})
    display = _choice(o, "display", "stack", {"overlay": 0, "0": 0, "stack": 1, "1": 1, "parade": 2, "2": 2})
    mirror = int(switch(o.get("mirror", "1")))
    intensity = int(_f32(o, "intensity", .04) * 255)
    order = _components(f, _int(o, "components", 1, 1, 15))
    rgb = int("r" in f.comps)
    bg = [0] if f.fmt == "gray" else [0, 0, 0] if rgb else [0, 127, 127]
    n = len(order)
    w, h = (256, f.h) if row else (f.w, 256)
    if display:
        if (display == 1) == bool(row):
            w *= n
        else:
            h *= n
    fmt = "gray" if f.fmt == "gray" else _out_format(f)
    _replace(f, "waveform", fmt, (w, h), w=f.w, h=f.h, row=row, display=display, mirror=mirror, intensity=intensity, order=order, bg=bg, rgb=rgb)
    f.full = True


def _vectorscope(f, o):
    _choice(o, "envelope", "none", {"none": 0, "0": 0})
    _choice(o, "graticule", "none", {"none": 0, "0": 0})
    for key, only in (("lthreshold", 0), ("hthreshold", 1), ("tint0", 0), ("tint1", 0)):
        if _float(o, key, only, -1, 1) != only:
            raise ValueError(f"vectorscope: {key} is not supported")
    modes = {"tint": "tint", "gray": "tint", "0": "tint", "color": "color", "1": "color", "color2": "color2", "2": "color2",
             "color3": "color3", "3": "color3", "color5": "color5", "5": "color5"}
    mode = _choice(o, "mode", "gray", modes)
    x, y = _int(o, "x", 1, 0, 2), _int(o, "y", 2, 0, 2)
    rgb = int("r" in f.comps)
    if x == y or f.fmt == "gray" or mode in ("tint", "color2", "color3") and {x, y} != {1, 2}:
        raise ValueError(f"vectorscope: mode {mode} of the components {x} and {y} of {f.fmt}")
    _replace(f, "vectorscope", _out_format(f), (256, 256), x=x, y=y, mode=mode, intensity=int(_f32(o, "intensity", .004) * 255), rgb=rgb)


def _histogram(f, o):
    level, scale = _int(o, "level_height", 200, 50, 2048), _int(o, "scale_height", 12, 0, 40)
    if not scale:
        raise ValueError("histogram: scale_height=0")
    display = _choice(o, "display_mode", "stack", {"overlay": 0, "0": 0, "parade": 1, "1": 1, "stack": 2, "2": 2})
    _choice(o, "levels_mode", "linear", {"linear": 0, "0": 0})  # logarithmic takes log2 of the C library
    names = {"whiteonblack": 0, "blackonwhite": 1, "whiteongray": 2, "blackongray": 3, "coloronblack": 4, "coloronwhite": 5, "colorongray": 6,
             "blackoncolor": 7, "whiteoncolor": 8, "grayoncolor": 9}
    mode = _choice(o, "colors_mode", "whiteonblack", names | {str(v): v for v in names.values()})
    order = _components(f, _int(o, "components", 7, 1, 15))
    rgb = "r" in f.comps
    # the colours of vf_histogram.c, by the number of a plane: of G B R, or Y U V
    black, white, gray = (([0, 0, 0], [255, 255, 255]) if rgb else ([0, 127, 127], [255, 127, 127])) + ([127] * 3,)
    red, green, blue = ([255, 0, 0], [0, 255, 0], [0, 0, 255]) if rgb else ([127, 127, 255], [255, 127, 127], [127, 255, 127])
    by_plane = [red, green, blue] if rgb else [green, blue, red]
    by_plane_inverted = [red, green, blue] if rgb else [[0, 127, 127], blue, red]
    fg, bg = [white] * 3, [black] * 3
    if display:
        if mode in (1, 3, 5, 7):
            fg, bg = bg, fg
        if mode in (2, 3, 6):
            bg = [gray] * 3
        if mode in (4, 6):
            fg = by_plane
        if mode == 5:
            fg = by_plane_inverted
        if mode == 7:
            bg = by_plane
        if mode in (8, 9):
            bg = by_plane_inverted
        if mode == 9:
            fg = [gray] * 3
    n = len(order)
    w, h = 256 * (n if display == 1 else 1), (level + scale) * (n if display == 2 else 1)
    fmt = _out_format(f)
    _replace(f, "histogram", fmt, (w, h), level=level, scale=scale, display=display, order=order,
             fg=[v for c in fg for v in c], bg=[v for c in bg for v in c], mid=0 if rgb else 127)


FILTERS = {
    "histeq": (PACKED_RGB, ["strength", "intensity", "antibanding"], one(_histeq)),
    "midequalizer": (SHOWN, ["planes"], _midequalizer),
    "waveform": (SHOWN, ["mode/m", "intensity/i", "mirror/r", "display/d", "components/c", "envelope/e", "filter/f", "graticule/g", "opacity/o",
                         "flags/fl", "scale/s", "bgopacity/b", "tint0/t0", "tint1/t1", "fitmode/fm", "input"], one(_waveform)),
    "vectorscope": (("yuv420p", "yuv422p", "yuv444p", "gbrp"),
                    ["mode/m", "x", "y", "intensity/i", "envelope/e", "graticule/g", "opacity/o", "flags/f", "bgopacity/b", "lthreshold/l",
                     "hthreshold/h", "colorspace/c", "tint0/t0", "tint1/t1"], one(_vectorscope)),
    "histogram": (SHOWN, ["level_height", "scale_height", "display_mode/d", "levels_mode/m", "components/c", "fgopacity/f", "bgopacity/b",
                          "colors_mode/l"], one(_histogram)),
}
