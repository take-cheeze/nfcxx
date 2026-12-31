"""The options of the filters of scripts/vision_filters_counts.py. FILTERS is as in scripts/vision_ffmpeg_filters.py."""
import numpy as np

from vision_ffmpeg_filters import ALL, ALPHA, RGBA4, RGBS, _alike, _choice, _float, _int, _planes, one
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


def _histogram_colours(f, o, display):
    """(foregrounds, backgrounds) of vf_histogram.c by the number of a plane, a colour being a value for each plane."""
    names = {"whiteonblack": 0, "blackonwhite": 1, "whiteongray": 2, "blackongray": 3, "coloronblack": 4, "coloronwhite": 5, "colorongray": 6,
             "blackoncolor": 7, "whiteoncolor": 8, "grayoncolor": 9}
    mode = _choice(o, "colors_mode", "whiteonblack", names | {str(v): v for v in names.values()})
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
    return fg, bg


def _thistogram(f, o):
    """vf_histogram.c as thistogram: each frame writes a column into a picture that goes from frame to frame."""
    width = _int(o, "width", 0, 0, 8192) or f.w
    display = _choice(o, "display_mode", "stack", {"overlay": 0, "0": 0, "parade": 1, "1": 1, "stack": 2, "2": 2})
    _choice(o, "levels_mode", "linear", {"linear": 0, "0": 0})
    if switch(o.get("envelope", "0")):
        raise ValueError("thistogram: envelope")
    slides = {"frame": 0, "0": 0, "replace": 1, "1": 1, "scroll": 2, "2": 2, "rscroll": 3, "3": 3}  # picture: one frame for many
    slide = _choice(o, "slide", "replace", slides)
    order = _components(f, _int(o, "components", 7, 1, 15))
    n = len(order)
    if slide == 2 and display == 1 and n > 1:
        raise ValueError("thistogram: scroll of a parade, which writes outside of its rows")
    bg = [0, 0, 0] if "r" in f.comps else [0, 127, 127]  # there is no colors_mode here
    w, h = width * (n if display == 1 else 1), 256 * (n if display == 2 else 1)
    fmt = _out_format(f)
    picture = [f.state((h, w)) for _ in range(3)]
    column = [f.state((1, 1)) for _ in range(2)]  # the column of the next frame + 1, as two bytes; 0: the picture is empty
    states = [*picture, *column]
    f.flush()
    outs = [f._name() for _ in range(3)]
    f._node("thistogram", [*f.names, *(a for a, _ in states)], [*outs, *(b for _, b in states)], width=width, display=display,
            slide=slide, order=order, bg=bg,
            start=[0, 0, 0] if "r" in f.comps else [0, 128, 128])
    f.names = outs
    f._be(fmt, w, h)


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
    fg, bg = _histogram_colours(f, o, display)
    order = _components(f, _int(o, "components", 7, 1, 15))
    rgb = "r" in f.comps
    n = len(order)
    w, h = 256 * (n if display == 1 else 1), (level + scale) * (n if display == 2 else 1)
    fmt = _out_format(f)
    _replace(f, "histogram", fmt, (w, h), level=level, scale=scale, display=display, order=order,
             fg=[v for c in fg for v in c], bg=[v for c in bg for v in c], mid=0 if rgb else 127)


def _drawn_colour(f, rgba):
    """ff_draw_color: the bytes of a colour for each plane. A yuv format without a marked range is limited."""
    named = dict(zip("rgba", rgba))
    if "r" in f.comps:
        return [named.get(c, 0) for c in f.comps]
    v = [c / 255. for c in rgba[:3]]
    kr, kg, kb = .299, .587, .114
    bscale, rscale = .5 / (kb - 1.0), .5 / (kr - 1.0)
    matrix = (kr, kg, kb), (bscale * kr, bscale * kg, .5), (.5, rscale * kg, rscale * kb)
    yuv = []
    for i, m in enumerate(matrix):
        y = v[0] * m[0] + v[1] * m[1] + v[2] * m[2]
        y *= (224. if i else 219.) / 255.
        y += (128. if i else 16.) / 255.
        yuv.append(int(y * 255 + .5))
    return [rgba[3] if c == "a" else yuv["yuv".index(c)] if c in "yuv" else yuv[0] for c in f.comps]


def _datascope(f, o):
    text = o.get("size", "hd720")
    named = {"qcif": (176, 144), "cif": (352, 288), "vga": (640, 480), "svga": (800, 600), "xga": (1024, 768),
             "hd480": (852, 480), "hd720": (1280, 720), "hd1080": (1920, 1080)}
    if text in named:
        w, h = named[text]
    elif len(text.split("x")) == 2 and all(t.isdigit() and int(t) for t in text.split("x")):
        w, h = (int(t) for t in text.split("x"))
    else:
        raise ValueError(f"datascope: the size {text}")
    if w > 4096 or h > 4096:
        raise ValueError("datascope: a picture above 4096 pixels across or down")
    x, y = _int(o, "x", 0, 0, 2 ** 31 - 1), _int(o, "y", 0, 0, 2 ** 31 - 1)
    mode = _choice(o, "mode", "mono", {"mono": 0, "0": 0, "color": 1, "1": 1, "color2": 2, "2": 2})
    dec = _choice(o, "format", "hex", {"hex": 0, "0": 0, "dec": 1, "1": 1})
    axis = int(switch(o.get("axis", "0")))
    components = _int(o, "components", 15, 1, 15)
    background = int(np.float32(_float(o, "opacity", .75, 0, 1)) * np.float32(255))
    f.flush()
    comps = "y" if f.fmt == "gray" else f.comps
    sub = f.sub
    colours = {name: _drawn_colour(f, rgba) for name, rgba in
               (("black", (0, 0, 0, background)), ("white", (255,) * 4), ("yellow", (255, 255, 0, 255)), ("gray", (77, 77, 77, 255)))}
    outs = [f._name() for _ in sub]
    f._node("datascope", f.names, outs, w=w, h=h, x=min(x, f.w), y=min(y, f.h), mode=mode, axis=axis,
            components=components, dec=dec, comps=comps, packed=int(f.fmt in RGBA4), shift_h=[s for _, s in sub], shift_w=[s for s, _ in sub], **colours)
    f.names = outs
    f._be(f.fmt, w, h)
    f.square = True


def _pixscope(f, o):
    xpos, ypos = (np.float32(_float(o, k, .5, 0, 1)) for k in "xy")
    wx, wy = (np.float32(_float(o, k, -1, -1, 1)) for k in ("wx", "wy"))
    sw, sh = (_int(o, k, 7, 1, 80) for k in "wh")
    opacity = np.float32(_float(o, "o", .5, 0, 1))
    if f.w < 640 or f.h < 480:
        raise ValueError("pixscope: a frame below 640x480")
    x, y = int(xpos * np.float32(f.w - 1)), int(ypos * np.float32(f.h - 1))
    if x + sw >= f.w or y + sh >= f.h:
        x, y = min(x, f.w - sw), min(y, f.h - sh)
    ww, wh = 300, 480

    def place(room, at):
        return int(np.float32(room) * (at if at >= 0 else -at))
    X, Y = place(f.w - ww, wx), place(f.h - wh, wy)
    # a window that would cover the scope goes to the other side
    if wx < 0 and x + sw >= X and x + sw <= X + ww and y + sh >= Y and y + sh <= Y + wh:
        X = int(np.float32(f.w - ww) * (np.float32(1) + wx))
    if wy < 0 and x + sw >= X and x + sw <= X + ww and y + sh >= Y and y + sh <= Y + wh:
        Y = int(np.float32(f.h - wh) * (np.float32(1) + wy))
    if X + int((ww - 4 - sw * (ww // sw)) / 2) < 0:
        raise ValueError("pixscope: its cells start left of the frame, where 6.1.1 writes into the row above")
    f.flush()
    comps = "y" if f.fmt == "gray" else f.comps
    named = (("black", (0, 0, 0)), ("white", (255, 255, 255)))
    # of the components in their order
    ink = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)] if "r" in comps else [(255, 255, 255), (0, 0, 255), (255, 0, 0), (255, 255, 255)]
    colours = {name: _drawn_colour(f, (*rgb, 255)) for name, rgb in (*named, *((f"ink{i}", c) for i, c in enumerate(ink)))}
    dark_a = int(opacity * np.float32(255))
    sub = f.sub
    outs = [f._name() for _ in sub]
    f._node("pixscope", f.names, outs, x=x, y=y, w=sw, h=sh, wx=X, wy=Y, comps=comps, shift_h=[s for _, s in sub],
            shift_w=[s for s, _ in sub], dark_a=dark_a, dark=_drawn_colour(f, (0, 0, 0, dark_a)), **colours)
    f.names = outs


FILTERS = {
    "pixscope": ((*ALL, "yuv440p", *ALPHA, "bgr0"), ["x", "y", "w", "h", "o", "wx", "wy"], one(_pixscope)),
    "datascope": ((*ALL, "yuv440p", *ALPHA, "bgr0"), ["size/s", "x", "y", "mode", "axis", "opacity", "format", "components"], one(_datascope)),
    "histeq": (PACKED_RGB, ["strength", "intensity", "antibanding"], one(_histeq)),
    "midequalizer": (SHOWN, ["planes"], _midequalizer),
    "waveform": (SHOWN, ["mode/m", "intensity/i", "mirror/r", "display/d", "components/c", "envelope/e", "filter/f", "graticule/g", "opacity/o",
                         "flags/fl", "scale/s", "bgopacity/b", "tint0/t0", "tint1/t1", "fitmode/fm", "input"], one(_waveform)),
    "vectorscope": (("yuv420p", "yuv422p", "yuv444p", "gbrp"),
                    ["mode/m", "x", "y", "intensity/i", "envelope/e", "graticule/g", "opacity/o", "flags/f", "bgopacity/b", "lthreshold/l",
                     "hthreshold/h", "colorspace/c", "tint0/t0", "tint1/t1"], one(_vectorscope)),
    "histogram": (SHOWN, ["level_height", "scale_height", "display_mode/d", "levels_mode/m", "components/c", "fgopacity/f", "bgopacity/b",
                          "colors_mode/l"], one(_histogram)),
    "thistogram": (SHOWN, ["width/w", "display_mode/d", "levels_mode/m", "components/c", "bgopacity/b", "envelope/e", "ecolor/ec", "slide"], one(_thistogram)),
}
