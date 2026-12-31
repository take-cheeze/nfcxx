"""The filters of an ffmpeg graph that make a frame of several frames of the video, or other numbers of frames than they get.

FILTERS is as in scripts/vision_ffmpeg_filters.py. Such a filter asks its frame for those of other times (Frame.times), and answers
the frame that it makes, or Results if one run makes several. The arithmetic is that of scripts/vision_filters_time.py.
"""
import fractions
import math
import re

import numpy as np

import vision_ffmpeg_filters as base
import vision_filters_xfade as xfade
from vision_ffmpeg_filters import ALL, P4, PLANAR, Results, _alike, _choice, _float, _int, _is, _planes, colour, f32, one, pick
from vision_ffmpeg_text import Expression, switch
from vision_filters_key import libm
from vision_filters_time import lagfun_table

_STUDIO = ("yuv420p", "yuv422p", "yuv444p", "yuv440p")  # black is 16 in these, 0 in the others, yuva too
_FADED = (*(f for f in ALL if f != "gray"), *base.RGBA, "yuva420p", "yuva422p", "yuva444p")
_TOP = {"top": 0, "t": 0, "0": 0, "bottom": 1, "b": 1, "1": 1}
_MARK = ("tff", "bff")


# --- windows

def _tmix(f, o):
    n = _int(o, "frames", 3, 1, 1024)
    if n > 32:
        raise ValueError(f"{n} frames")
    return base._mix(f.times(range(1 - n, 1)), {"weights": "1 1 1"} | o, True) if n > 1 else f


def _tmedian(f, o):
    r = _int(o, "radius", 1, 1, 127)
    if r > 7:
        raise ValueError(f"the radius {r}")
    return base._xmedian(f.times(range(-r, r + 1), False, first=r, after=r, late=-r, least=2 * r + 1), o)


def _with_previous(run):
    """tblend and tlut2: the first frame makes none."""
    return lambda f, o: run(f.times([0, -1], False, first=1, least=2), o)


def _amplify(f, o):
    r = _int(o, "radius", 2, 1, 63)
    if r > 16:
        raise ValueError(f"the radius {r}")
    k = {n: float(f32(_float(o, n, d, 0, 65535))) for n, d in (("factor", 2), ("threshold", 10), ("tolerance", 0), ("low", 65535), ("high", 65535))}
    k |= {n: int(k[n]) for n in ("low", "high")}
    fs = f.times(range(-r, r + 1), False, first=r + 1, after=r, late=-r, least=2 * r + 2)
    out, bits = fs[r], _int(o, "planes", 7, 0, 15)
    before = out.fork()
    for p in range(len(out.sub)):
        if bits >> p & 1:
            fs[r] = before
            fs[0].on([p], "amplify", others=fs[1:], **k)
            out.names[p] = fs[0].names[p]
    return out


def _tmidequalizer(f, o):
    r = _int(o, "radius", 5, 1, 127)
    if r > 16:
        raise ValueError(f"the radius {r}")
    if f.w * f.h >= 2 ** 24:
        raise ValueError("2^24 pixels or more, which ffmpeg counts in float")
    sigma = f32(r) * f32(_float(o, "sigma", .5, 0, 1))
    with np.errstate(divide="ignore"):
        exponents = [f32(np.float64(-0.5) * (n + 1) * (n + 1) / np.float64(sigma * sigma)) for n in range(r)]
    kernel = [float(libm("expf", 1, f32)(float(e))) for e in exponents]
    # vf_tmidequalizer.c: a video of r frames or fewer ends on copies of its first frame
    fs = f.times(range(-r, r + 1), least=r + 1)
    out, bits = fs[r], _int(o, "planes", 15, 0, 15)
    before = out.fork()
    for p in range(len(out.sub)):
        if bits >> p & 1:
            fs[r] = before
            fs[0].on([p], "tmidequalizer", others=fs[1:], kernel=kernel)
            out.names[p] = fs[0].names[p]
    return out


def _atadenoise(f, o):
    n = _int(o, "s", 9, 5, 129) | 1
    if n > 33:
        raise ValueError(f"{n} frames")
    serial = _choice(o, "a", "p", {"p": 0, "0": 0, "s": 1, "1": 1})
    fs = f.times(range(-(n // 2), n // 2 + 1), least=n // 2, end=n // 2)  # behind the last frame it takes that one again
    out = fs[n // 2].fork()
    for p in range(len(f.sub)):
        a, b = (int(f32(_float(o, f"{p}{k}", d, 0, most)) * f32(256) - f32(1)) for k, d, most in (("a", .02, .3), ("b", .04, 5)))
        if _float(o, f"{p}s", 32767, 0, 32767) != 32767:
            raise ValueError("sigma")
        if _int(o, "p", 7, 0, 15) >> p & 1:
            if min(a, b) < 0:
                raise ValueError("a threshold of 0")
            fs[0].on([p], "atadenoise", others=fs[1:], thresholds=[a, b], serial=serial)
            out.names[p] = fs[0].names[p]
    return out


def _deflicker(f, o):
    n = _int(o, "size", 5, 2, 129)
    mode = _choice(o, "mode", "am", {"am": "am", "0": "am", "hm": "hm", "2": "hm", "qm": "qm", "3": "qm"})  # the others are by libm
    if switch(o.get("bypass", "0")):
        return f
    if 255 * f.w * f.h >= 2 ** 31:
        raise ValueError(f"{f.w}x{f.h}: sums of more than 31 bits")
    fs = f.times(range(n), least=n)
    fs[0].on([0], "deflicker", others=fs[1:], mode=mode)
    return fs[0]


def _dedot(f, o):
    what = o.get("m", "dotcrawl+rainbows").split("+")
    if any(w not in ("dotcrawl", "rainbows", "0", "1", "2", "3") for w in what):
        raise ValueError(f"m={o['m']}")
    lt, tl, tc, ct = (int(f32(_float(o, k, d, 0, 1)) * f32(255)) for k, d in (("lt", .079), ("tl", .079), ("tc", .058), ("ct", .019)))
    fs = f.times([-2, -1, 0, 1, 2], least=2)
    out = fs[2].fork()
    for p, name, on, a in [(0, "dotcrawl", {"dotcrawl", "1", "3"}, {"spatial": lt, "temporal": tl})] + [
            (p, "rainbows", {"rainbows", "2", "3"}, {"temporal": tc, "least": ct}) for p in (1, 2)]:
        if on & set(what):
            fs[0].on([p], name, others=fs[1:], **a)
            out.names[p] = fs[0].names[p]
    return out


# --- by the number of the frame

def _fade(f, o):
    kind = _choice(o, "type", "in", {"in": 0, "0": 0, "out": 1, "1": 1})
    start = _int(o, "start_frame", 0, 0, 2 ** 31 - 1)
    frames = _int(o, "nb_frames", 25, 1, 2 ** 31 - 1)
    alpha = int(switch(o.get("alpha", "0")))
    rgba = colour(o.get("color", "black"))
    black = tuple(rgba) == (0, 0, 0, 255)
    at, length = (_microseconds(o.get(k, "0")) for k in ("start_time", "duration"))
    if alpha and "a" not in f.comps:
        raise ValueError(f"the alpha of {f.fmt}: it would convert")
    if f.fmt == "gray" or "x" in f.comps or (not black and "r" not in f.comps) or (alpha and not black and f.fmt.startswith("yuva")) or (f.fmt == "gbrap" and not black and not alpha):
        raise ValueError(f"it would convert {f.fmt}")
    if "r" not in f.comps and f.full:
        raise ValueError("frames of the full range: it depends on how they are named")
    step, per_second = 1, None
    if at or length:
        if not f.timing or f.view:
            raise ValueError("by the time: the times of the frames are not known here")
        step, per_second = f.timing
        at, length = (int(v * per_second / 1000000 + fractions.Fraction(1, 2)) for v in (at, length))  # to the nearest, halves up
        if not length and _microseconds(o.get("duration", "0")):
            raise ValueError("a duration of no tick")
    # vf_fade.c: nothing before the frame `start` and the time `at`, from then on the factor grows; a start that is not given is
    # that of the other kind at the first frame of the fade
    first = max(start, -(-at // step))
    base, per_frame = (start or (first if at else 0), (1 << 16) // frames) if not length else (at or (first * step if start else 0), 65535)
    if length:
        done = (base + length) // step + 1
        mul, over = step, length
    else:
        done = base + frames + 1
        mul, over = 1, 1
    done = max(done, first)
    if done > 2 ** 30 or done * mul * per_frame >= 2 ** 62:
        raise ValueError(f"a fade that ends at the frame {done}")
    number = f.number()
    n = f.size(0)
    f.flush()
    studio = f.fmt in _STUDIO
    rgb, packed = "r" in f.comps, "r" in f.comps and f.fmt not in ("gbrp", "gbrap")
    for p, c in enumerate(f.comps):
        # the alpha alone; the colours alone; or everything but the alpha, which the packed formats have among the others
        if not (c == "a" if alpha else c != "a" if rgb and not black else c != "a" or packed):
            continue
        if rgb and not black and not alpha:
            value, half = rgba["rgba".index(c)], 1 << 15
        elif c in "uv":
            value, half = 128, 8421367 - 128 * 65536
        else:
            value, half = 16 if studio and not alpha else 0, 1 << 15
        out = f._name()
        f._node("fade", [f.names[p], number], [out], first=first, done=done, step=mul, base=base, per=per_frame, over=over, turn=kind, colour=value, half=half)
        f.names[p] = out
    return f


def _microseconds(text):
    """A duration as ffmpeg writes one, of seconds only: [-]S[.m]."""
    if not re.fullmatch(r"\d+(\.\d*)?", text):
        raise ValueError(f"the duration {text}: only seconds")
    whole, _, part = text.partition(".")
    return int(whole or 0) * 1000000 + int((part + "000000")[:6])


# --- interlaced video

_PARITY = {"tff": "tff", "0": "tff", "bff": "bff", "1": "bff", "auto": None, "-1": None}
_DEINT = {"all": 0, "0": 0, "interlaced": 1, "1": 1}


def _deinterlace(name, modes, default):
    def add(f, o):
        parity = _choice(o, "parity", "auto", _PARITY)
        mode = _choice(o, "mode", default, modes)
        if _choice(o, "deint", "all", _DEINT) and not f.interlaced():
            return f
        tff = (parity or f.interlaced() or "tff") == "tff"
        if f.h < (4 if name == "bwdif" else 3) or f.w < 3:
            raise ValueError(f"{f.w}x{f.h}")
        fs = f.times([-1, 0, 1], least=1 if name == "yadif" else 2)
        out, alone = Results(), "inner" if f.like[3] else "all"
        for second in range(1 + mode % 2):
            g, prev = fs[1].fork(), fs[0].fork()
            for p in range(len(f.sub)):
                if name == "w3fdif":  # what it calls the first field is the other one
                    g.on([p], name, others=[fs[2 if second else 0]], made=int(second != tff), complex=_choice(o, "filter", "complex", {"simple": 0, "0": 0, "complex": 1, "1": 1}))
                    continue
                more = {"spatial": int(mode < 2)} if name == "yadif" else {"intra": alone if ("last" if second else "first") in f.edge else "none"}
                prev.on([p], name, others=fs[1:], made=int(tff) ^ second, second=second, **more)
                g.names[p] = prev.names[p]
            g.field = None
            if name == "bwdif":
                g.edges |= {"last" if second else "first"}
            out.append(g)
        return out if len(out) > 1 else out[0]
    return add


def _kerndeint(f, o):
    threshold, order, how, two_way = _int(o, "thresh", 10, 0, 255), *(int(switch(o.get(k, "0"))) for k in ("order", "map", "twoway"))
    if switch(o.get("sharp", "0")) and not how:
        raise ValueError("sharp")
    fs = f.times([-1, 0])
    everywhere = int("first" in f.edge or not threshold)
    for p in range(len(f.sub)):
        fs[0].on([p], "kerndeint", others=fs[1:], made=order, threshold=threshold, two_way=two_way, all=everywhere, alone=int("first" in f.edge), range=[16, 240 if p else 235], color=(128 if p else 235) if how else -1)
    fs[0].field = None
    fs[0].edges |= {"first"}
    return fs[0]


def _phase(f, o):
    mode = _choice(o, "mode", "A", {"p": None, "0": None, "t": 1, "1": 1, "b": 0, "2": 0})
    if mode is None:
        return f
    fs = f.times([0, -1])
    for p in range(len(f.sub)):
        y = np.arange(f.size(p)[0])
        pick(fs, p, np.where(y % 2 == mode, y + len(y), y))
    return fs[0]


def _woven(fs, upper, h):
    """A frame of the height h whose even rows are those of fs[not upper], and the odd ones those of the other."""
    f = fs[0]
    for p, (_, sh) in enumerate(f.sub):
        n, rows = f.size(p)[0], np.arange(-(-h >> sh))
        if rows[-1] // 2 >= n:
            raise ValueError(f"{f.h} rows of {f.fmt}")
        pick(fs, p, rows // 2 + n * (rows % 2 != (0 if upper else 1)))
    f.h = h
    return f


def _fields(fs, upper):
    """A frame of the even rows of the one and the odd rows of the other: upper: the even rows are those of the first."""
    for p in range(len(fs[0].sub)):
        n = np.arange(fs[0].size(p)[0])
        pick(fs, p, np.where((n % 2 == 0) == upper, n, n + len(n)))
    return fs[0]


def _marked(f, mark):
    f.field = mark
    return f


def _weave(f, o):
    first = _choice(o, "first_field", "top", _TOP)
    return _marked(_woven(f.times([0, 1], False, step=2, after=1, least=2), not first, 2 * f.h), _MARK[first])


def _doubleweave(f, o):
    first = _choice(o, "first_field", "top", _TOP)
    out = Results()
    for i in (0, 1):
        g = _woven(f.times([i, i + 1], False, step=2, after=i + 1, least=2), bool(first) == bool(i), 2 * f.h)
        out.append(_marked(g, _MARK[first]))
    return out


def _separatefields(f, o):
    if f.h % (2 << f.sub[-1][1]):
        raise ValueError(f"{f.h} rows of {f.fmt}")
    second = f.interlaced() == "tff"  # the other field is first in a frame without a mark
    out = Results()
    for start in (not second, second):
        g = f.fork()
        for p in range(len(f.sub)):
            g.on([p], "field", type="bottom" if start else "top")
        g.h, g.field = f.h // 2, None
        out.append(g)
    return out


_MODES = "merge drop_even drop_odd pad interleave_top interleave_bottom interlacex2 mergex2".split()
_FLAGS = {"low_pass_filter": 1, "vlpf": 1, "complex_filter": 2, "cvlpf": 2, "exact_tb": 0, "bypass_il": 4, "0": 0}


def _tinterlace(f, o):
    mode = _choice(o, "mode", "merge", {n: n for n in _MODES} | {str(i): n for i, n in enumerate(_MODES)})
    flags = [_FLAGS.get(w) for w in o.get("flags", "0").split("+")]
    if None in flags:
        raise ValueError(f"flags={o['flags']}")
    if mode.startswith("interleave"):
        return _interleaved(f, mode == "interleave_top", max((v for v in flags if v < 4), default=0), 4 in flags)
    if mode.startswith("drop"):
        odd = int(mode == "drop_odd")
        return f.times([odd], False, step=2, after=1, late=odd, least=2)[0]
    if mode in ("merge", "mergex2", "pad") and (f.h % 2 and f.sub[-1][1]):
        raise ValueError(f"{f.h} rows of {f.fmt}")
    if mode == "merge":
        return _marked(_woven(f.times([0, 1], False, step=2, after=1, least=2), True, 2 * f.h), "tff")
    out = Results()
    if mode == "interlacex2":
        cur, after = f.times([0, 1], False, after=1, least=2)
        tff = f.interlaced() == "tff"
        out.append(_marked(cur.fork(), "tff" if tff else "bff"))
        out.append(_marked(_fields([cur, after], not tff), "bff" if tff else "tff"))
        return out
    for i in (0, 1):
        fs = f.times([i, i + 1], False, step=2, after=i + 1, least=2)
        if mode == "pad":
            fs[1] = fs[0].fork()
            for p, own in enumerate(fs[1].lines):
                _is([(0 if f.full else 16) if p == 0 else 128] * 256, fs[1], p)
        out.append(_woven(fs, i == 0, 2 * f.h))
        if mode == "mergex2":
            out[-1].field = "tff"
    return out


def _interleaved(f, tff, lowpass, bypass):
    if bypass and f.interlaced():
        raise ValueError("frames that are interlaced already")
    fs = f.times([0, 1], False, step=2, after=1, least=2)
    for i, g in enumerate(fs):
        for p in range(len(f.sub)):
            n, start = f.size(p)[0], int(tff) ^ i ^ 1
            if lowpass and n > 1:
                g.on([p], "lowpass", first=start, complex=int(lowpass == 2))
            else:
                pick([g], p, range(start, n, 2) if n > 1 else [0])
    for p in range(len(f.sub)):
        n = np.arange(f.size(p)[0])
        both = [len(n[int(tff) ^ i ^ 1::2]) for i in (0, 1)]
        pick(fs, p, n // 2 + both[0] * (n % 2 != 1 - int(tff)))
    return _marked(fs[0], "tff" if tff else "bff")


def _interlace(f, o):
    tff = _choice(o, "scan", "tff", {"tff": True, "0": True, "bff": False, "1": False})
    return _interleaved(f, tff, _choice(o, "lowpass", "linear", {"off": 0, "0": 0, "linear": 1, "1": 1, "complex": 2, "2": 2}), True)


def _telecine(f, o):
    first, pattern = _choice(o, "first_field", "top", _TOP), o.get("pattern", "23")
    if not pattern.isdigit() or not pattern.isascii():
        raise ValueError(f"the pattern {pattern}")
    results, kept, n = [], None, 0  # (the frame for one field, that for the other)
    while not n or n % len(pattern) or kept is not None:
        count = int(pattern[n % len(pattern)])
        if count and kept is not None:
            results.append((kept, n))
            count, kept = count - 1, None
        results += [(n, n)] * (count // 2)
        kept = n if count % 2 else kept
        n += 1
    if not results or n > 64:
        raise ValueError(f"the pattern {pattern}")
    out = Results()
    for a, b in results:
        fs = f.times([a, b], False, step=n, after=b)
        out.append(fs[0] if a == b else _marked(_fields(fs, not first), _MARK[first]))
    return out if len(out) > 1 else out[0]


def _detelecine(f, o):
    """vf_detelecine.c, run on the numbers of the frames: each result is a whole frame, or a field of one frame and the other
    field of the frame before it. What it keeps goes round with the pattern, which then repeats."""
    first, pattern = _choice(o, "first_field", "top", _TOP), o.get("pattern", "23")
    if not pattern.isdigit() or not pattern.isascii() or "0" in pattern:  # a 0 takes no frame, but ffmpeg's rate counts it
        raise ValueError(f"the pattern {pattern}")
    if _int(o, "start_frame", 0, 0, 13):
        raise ValueError("start_frame")
    results = []  # (the frame for one field, that for the other, the frame that they come with)
    pos, skip, kept, n = 0, 0, None, 0

    def length():
        nonlocal pos
        got = 0
        while not got and pos < len(pattern):
            got, pos = int(pattern[pos]), pos + 1
        pos %= len(pattern)
        return got

    while not n or pos or skip or kept is not None:
        if n >= 64:
            raise ValueError(f"the pattern {pattern}")
        if skip >= 2:
            skip -= 2
        elif skip:
            kept, skip = n, 0
        else:
            count = length()
            if count == 1 and kept is not None:
                results.append((kept, kept, n))
                count, kept = length(), None
            if count and kept is not None:
                results.append((n, kept, n))
                kept = n if count <= 2 else None
                count = max(count - 3, 0)
            elif count:
                results.append((n, n, n))
                if count == 1:
                    kept = n
                count = count - 2 if count >= 2 else 0
            if count == 1 and kept is not None:
                count, kept = 0, None
            skip = count
        n += 1
    if not results:
        raise ValueError(f"the pattern {pattern}")
    out = Results()
    for a, b, after in results:
        fs = f.times([a, b], False, step=n, after=after)
        out.append(fs[0] if a == b else _fields(fs, not first))
    return out if len(out) > 1 else out[0]


# --- other numbers of frames

def _setpts(f, o):
    """The times are those that the frames are at already (PTS), or those from 0 on again: after trim (PTS-STARTPTS), or after
    frames were taken out (N/FRAME_RATE/TB)."""
    text = re.sub(r"\s", "", o.get("expr", "PTS"))
    if text == "PTS":
        return f
    if text == "PTS-STARTPTS":
        how = "start"
    elif text in ("N/FRAME_RATE/TB", "N/(FRAME_RATE*TB)"):
        how = "count"
    else:
        raise ValueError(f"the expression {text}: only PTS, PTS-STARTPTS, N/FRAME_RATE/TB")
    if how == "start" and any(v.startswith("select:") for v in f.view):
        raise ValueError("behind select: PTS-STARTPTS leaves the gaps")
    if how == "count":
        if not f.timing:
            raise ValueError("the times of the frames are not known here")
        step, per_second = f.timing
        rate, base = per_second / step, 1 / per_second
        rate, base = rate.numerator / rate.denominator, base.numerator / base.denominator
        # ffmpeg computes it in double and cuts it off. The encoder rounds the time to a whole number of frames again, so it is
        # the frame's own if less than half a frame is missing; where a frame has one tick, nothing may be. For over an hour
        times = (int(n / (rate * base) if "/(" in text else n / rate / base) for n in range(1 << 17))
        if any(2 * abs(t - n * step) >= step for n, t in enumerate(times)):
            raise ValueError("cut off, this is not the time of every frame at this rate")
    f.reorder("setpts", how)
    return f


_RATES = {"ntsc": fractions.Fraction(30000, 1001), "pal": fractions.Fraction(25), "film": fractions.Fraction(24), "ntsc_film": fractions.Fraction(24000, 1001)}
_ROUND = {"zero": "down", "0": "down", "down": "down", "2": "down", "inf": "up", "1": "up", "up": "up", "3": "up", "near": "near", "5": "near"}  # of numbers from 0 on


def _fps(f, o):
    if o.get("start_time") is not None:
        raise ValueError("start_time")
    rounding = _choice(o, "round", "near", _ROUND)
    ends = _choice(o, "eof_action", "round", {"round": rounding, "0": rounding, "pass": "up", "1": "up"})
    if not f.timing or f.view:
        raise ValueError("the times of the frames are not known here")
    step, per_second = f.timing
    source = per_second / step
    rate = _rate(o.get("fps", "25"), source)
    ratio = rate / source
    f.reorder("fps", ratio.numerator, ratio.denominator, rounding, ends, rate.numerator, rate.denominator)
    return f


_PER_FRAME = {"in", "on", "duration", "pduration", "in_time", "it", "out_time", "time", "ot", "frame", "pzoom", "px", "py"}


def _zoompan(f, o):
    """vf_zoompan.c with d=1 and expressions that are the same for every frame: a part of the frame, resized by swscale's bicubic."""
    if not f.timing or f.view or f.several:
        raise ValueError("zoompan: the times of the frames are not known here")
    source = fractions.Fraction(f.timing[1], f.timing[0])
    if _rate(o.get("fps", "25"), source) != source:
        raise ValueError("zoompan: fps other than the video's, which would give the frames other times")
    size = o.get("s", "hd720")
    named = {"qcif": (176, 144), "cif": (352, 288), "vga": (640, 480), "svga": (800, 600), "hd480": (852, 480), "hd720": (1280, 720),
             "hd1080": (1920, 1080)}
    got = named.get(size) or tuple(int(t) for t in size.split("x") if re.fullmatch(r"\d+", t))
    if len(got) != 2 or len(size.split("x")) != 2 and size not in named:
        raise ValueError(f"zoompan: the size {size}")
    w, h = got
    if not (0 < w <= 4096 and 0 < h <= 4096):
        raise ValueError(f"zoompan: the size {w}x{h}")
    sw, sh = max(s[0] for s in f.sub), max(s[1] for s in f.sub)
    # before a frame's first picture: zoom is 1, x and y are 0; sar is that of the input, which is not known here
    env = dict.fromkeys(_PER_FRAME, math.nan) | dict.fromkeys(("sar", "dar"), math.nan)
    env |= {"in_w": f.w, "iw": f.w, "in_h": f.h, "ih": f.h, "out_w": w, "ow": w, "out_h": h, "oh": h, "a": f.w / f.h,
            "hsub": 1 << sw, "vsub": 1 << sh, "zoom": 1.0, "x": 0.0, "y": 0.0}
    e = {k: Expression(o.get(k, o.get(long, d)), env) for k, long, d in (("z", "zoom", "1"), ("x", "x", "0"), ("y", "y", "0"), ("d", "d", "90"))}
    used = set().union(*(x.used for x in e.values()))
    if used & (_PER_FRAME | {"sar", "dar"}):
        raise ValueError(f"zoompan: {', '.join(sorted(used & (_PER_FRAME | {'sar', 'dar'})))}, which is not the same for every frame")
    if not 1 <= e["d"](env) < 2:
        raise ValueError("zoompan: d other than 1")
    zoom = min(max(e["z"](env), 1.0), 10.0)
    env["zoom"] = zoom
    cw, ch = int(f.w * (1.0 / zoom)), int(f.h * (1.0 / zoom))
    dx = min(max(e["x"](env), 0.0), float(max(f.w - cw, 0)))
    env["x"] = dx
    dy = min(max(e["y"](env), 0.0), float(max(f.h - ch, 0)))
    if e["x"].used & {"y"} or e["z"].used & {"x", "y"}:
        raise ValueError("zoompan: an expression of a value that is not set yet")
    x, y = int(dx) & ~((1 << sw) - 1), int(dy) & ~((1 << sh) - 1)
    for own, (a, b) in zip(f.lines, f.sub):
        own.append(f"crop {y >> b} {x >> a} {-(-ch >> b)} {-(-cw >> a)}")
    f.w, f.h = cw, ch
    f.scale(f.fmt, w, h, "bicubic")


def _rate(text, source):
    number = r"\d+(\.\d{1,6})?"
    if text == "source_fps":
        rate = source
    elif text in _RATES:
        rate = _RATES[text]
    elif re.fullmatch(f"{number}(/{number})?", text):
        top, _, below = text.partition("/")
        rate = fractions.Fraction(top) / fractions.Fraction(below or 1)
    else:
        raise ValueError(f"the rate {text}")
    if not 0 < rate < 2 ** 20 or max(rate.numerator, rate.denominator) >= 2 ** 31:
        raise ValueError(f"the rate {text}")
    return rate


def _framerate(f, o):
    """vf_framerate.c: output frame i is at i * s / r frames of the input. It is the frame before that, the one behind, or a mix
    of the two."""
    if not f.timing or f.view:
        raise ValueError("the times of the frames are not known here")
    step, per_second = f.timing
    source = per_second / step
    rate = _rate(o.get("fps", "50"), source)
    ratio = rate / source
    r, s = ratio.numerator, ratio.denominator
    if r > 64 or s > 64:
        raise ValueError(f"from the rate {source} to {rate}: the frames would repeat only after {s}")
    first, last = _int(o, "interp_start", 15, 0, 255), _int(o, "interp_end", 240, 0, 255)
    scene = _float(o, "scene", 8.2, 0, 100)
    scd = _choice(o, "flags", "scd", {"scd": True, "scene_change_detect": True, "1": True, "0": False})
    if f.h % (f.h // f.shape()[-1][0] if len(f.shape()) > 1 else 1):
        raise ValueError("an odd height, of which ffmpeg leaves the last row of chroma as it was")
    if scd and f.w < 32:  # its x86 sum of differences then takes bytes behind the row, and the row once more
        raise ValueError("a width below 32 with the scene score")
    plan = []  # of each frame: (the frame before, 128ths of the one behind that are mixed in, or 0 or 128 for one of the two)
    for i in range(r):
        k, m = divmod(i * s, r)
        x, x8 = (2 * 128 * m + r) // (2 * r), (2 * 256 * m + r) // (2 * r)
        mix = x < 128 and x8 <= last and x > 0 and x8 >= first
        if mix and not scd and scene == 0:  # no score is below 0: the nearer of the two
            x, mix = 128 * (x > 64), False
        plan.append((k, x if mix else 128 if x >= 128 or x8 > last else 0))
    scored = sorted({k for k, x in plan if 0 < x < 128})
    out = Results()
    for k, x in plan:
        # the pair that was scored last: before the first one there is none, and two times the first frame differ by 0
        j = max((n for n in [v - s for v in scored] + scored if n < k), default=0) if 0 < x < 128 else 0
        fs = f.times([k, k + 1, j, j + 1] if 0 < x < 128 else [k, k + 1], step=s, after=k, least=2)
        if x in (0, 128):
            out.append(fs[x // 128])
            continue
        for g in fs:
            g.flush()
        got = fs[0].fork()
        for p in range(len(got.sub)):
            name = got._name()
            inp = [fs[0].names[p], fs[1].names[p]] + ([g.names[0] for g in fs] if scd else [])
            got._node("framerate", inp, [name], factor=x, scene=float(scene))
            got.names[p] = name
        out.append(got)
    return out if len(out) > 1 else out[0]

def _minterpolate(f, o):
    """vf_minterpolate.c with mi_mode=dup or blend: output frame i is at i * s / r frames of the input, made of the frame before
    that and the one behind in 1024ths, which the times in ticks give. Its last frame is at the last but one of the input."""
    if not f.timing or f.view:
        raise ValueError("the times of the frames are not known here")
    step, per_second = f.timing
    source = per_second / step
    mode = _choice(o, "mi_mode", "mci", {"dup": "dup", "0": "dup", "blend": "blend", "1": "blend"})
    ratio = _rate(o.get("fps", "60"), source) / source
    r, s = ratio.numerator, ratio.denominator
    if r > 64 or s > 64:
        raise ValueError(f"from the rate {source} to {source * ratio}: the frames would repeat only after {s}")
    scd = _choice(o, "scd", "fdiff", {"fdiff": True, "1": True, "none": False, "0": False}) and mode == "blend"
    threshold = _float(o, "scd_threshold", 10, 0, 100)
    if scd and f.w < 32:  # its x86 sum of differences then takes bytes behind the row
        raise ValueError("a width below 32 with the detection of changes of scene")
    out = Results()
    for i in range(r):
        k, m = divmod(i * s, r)
        ticks = (2 * i * 1024 * step * s + r) // (2 * r)  # av_rescale: to the nearest, halves up
        alpha = (ticks - k * 1024 * step) // step if m else 0
        after = k + 1 + (m > 0)
        if alpha in (0, 1024) or mode == "dup":
            out.append(f.times([k + (alpha > 512)], step=s, after=after, least=3)[0])
            continue
        fs = f.times([k, k + 1, k - 1] if scd else [k, k + 1], step=s, after=after, least=3)
        for g in fs:
            g.flush()
        got = fs[0].fork()
        for p in range(len(got.sub)):
            name = got._name()
            inp = [fs[0].names[p], fs[1].names[p]] + ([fs[2].names[0], fs[0].names[0], fs[1].names[0]] if scd else [])
            got._node("minterpolate", inp, [name], alpha=alpha, threshold=float(threshold))
            got.names[p] = name
        out.append(got)
    return out if len(out) > 1 else out[0]


def _hints(path):
    """The lines of the file of fieldhint: (the frame of the top field, of the bottom one, the two letters behind)."""
    try:
        with open(path) as file:
            lines = file.read().split("\n")
    except OSError as e:
        raise ValueError(f"the file {path}: {e.strerror}") from None
    got = []
    for line in lines[:-1] if lines[-1] == "" else lines:
        if line.startswith(("#", ";")):
            continue
        m = re.fullmatch(r"\s*(-?[01]),\s*(-?[01])(?:\s+([-+=bt])(?:\s+([=bt]))?)?\s*", line)
        if not m or len(line) > 1000:
            raise ValueError(f"the file {path}: the line '{line[:40]}' (frames -1, 0 or 1, a hint -=+bt and a field =bt)")
        got.append((int(m[1]), int(m[2]), m[3] or "=", m[4] or "="))
    return got


def _fieldhint(f, o):
    """vf_fieldhint.c, mode=pattern: frame n takes its top field from frame n+tf and the bottom one from n+bf, after line n of
    the file, which starts over at its end. Before the first frame and behind the last one it takes that one again."""
    if _choice(o, "mode", "absolute", {"absolute": 0, "0": 0, "relative": 1, "1": 1, "pattern": 2, "2": 2}) != 2:
        raise ValueError("mode=absolute and relative end the video where the file does: only mode=pattern")
    if "hint" not in o:
        raise ValueError("no hint file")
    hints = _hints(o["hint"])
    if not 1 <= len(hints) <= 32:
        raise ValueError(f"{len(hints)} lines of hints, not from 1 to 32")
    heights = [f.size(p)[0] for p in range(len(f.sub))]
    if any(h % 2 for h in heights) or any(f.h & ((1 << sh) - 1) for _, sh in f.sub):
        raise ValueError("an odd height of a plane, where ffmpeg reads behind the picture")
    if any(h[2] == "+" for h in hints):
        raise ValueError("the hint +, which marks the frame as interlaced in the field order of the input")
    out = Results()
    for j, (top, bottom, hint, field) in enumerate(hints):
        frames, rows = [j + top, j + bottom], [0, 1]  # of the frame of each field, the row that it starts at
        for c in (field, hint):
            if c == "b":
                frames[0], rows[0] = frames[1], 1
            elif c == "t":
                frames[1], rows[1] = frames[0], 0
        same = frames[0] == frames[1]
        fs = f.times(frames[:1] if same else frames, step=len(hints), after=j)
        for p, n in enumerate(heights):
            y = np.arange(n)
            take = y - y % 2 + np.where(y % 2 == 0, rows[0], rows[1])
            if not same:
                take = np.where(y % 2 == 0, take, take + n)
            if not same or (take != y).any():
                pick(fs, p, take)
        out.append(_marked(fs[0], None) if hint == "-" else fs[0])
    return out if len(out) > 1 else out[0]


def _fieldmatch(f, o):
    """vf_fieldmatch.c with combmatch=none: each frame is as it is, or has one of its fields from the frame before (or behind),
    as the comparison of the fields says."""
    if _choice(o, "combmatch", "sc", {"none": 0, "0": 0, "sc": 1, "1": 1, "full": 2, "2": 2}):
        raise ValueError("combmatch looks for combs in what it made: only combmatch=none")
    _choice(o, "mode", "pc_n", {m: 0 for m in ("pc", "0", "pc_n", "1", "pc_u", "2", "pc_n_ub", "3")})  # they differ with combmatch
    for k in ("ppsrc",):
        if switch(o.get(k, "0")):
            raise ValueError(f"{k} is not supported")
    if _choice(o, "combdbg", "none", {"none": 0, "0": 0, "pcn": 1, "1": 1, "pcnub": 2, "2": 2}):
        raise ValueError("combdbg is not supported")
    orders = {"auto": -1, "-1": -1, "bff": 0, "0": 0, "tff": 1, "1": 1}
    order = _choice(o, "order", "auto", orders)
    if order < 0:
        order = {"bff": 0, "tff": 1, None: 1}[f.interlaced()]
    field = _choice(o, "field", "auto", {"auto": -1, "-1": -1, "bottom": 0, "0": 0, "top": 1, "1": 1})
    field = order if field < 0 else field
    y0, y1 = _int(o, "y0", 0, 0, 2 ** 31 - 1), _int(o, "y1", 0, 0, 2 ** 31 - 1)
    chroma = switch(o.get("mchroma", "1"))
    if f.w < 17 or any(f.size(p)[0] % 2 or f.size(p)[0] < 8 for p in range(len(f.sub))):
        raise ValueError(f"{f.w}x{f.h}: a plane of an odd height (its comparison reads a row that it did not write), or a small frame")
    if any(f.h & ((1 << sh) - 1) for _, sh in f.sub):
        raise ValueError(f"the height {f.h} of {f.fmt}")
    fs = f.times([-1, 0, 1])
    for g in fs:
        g.flush()
    out = fs[1].fork()
    names = [out._name() for _ in out.sub]
    planes = 3 if chroma else 1
    subs = [out.sub[p] for p in range(3)]
    out._node("fieldmatch", [g.names[p] for g in fs for p in range(3)], names, field=field, other=int(field != order),
              y0=y0, y1=y1, planes=planes, shifts=[s for pair in subs for s in pair], width=f.w)
    out.names = names
    return _marked(out, None)


def _framestep(f, o):
    step = _int(o, "step", 1, 1, 2 ** 31 - 1)
    return f.times([0], False, step=step)[0] if step > 1 else f


def _shuffleframes(f, o):
    to = [_whole(t) for t in o.get("mapping", "0").replace("|", " ").split()]
    if any(not 0 <= i < len(to) for i in to) or len(to) > 64:
        raise ValueError(f"the mapping {o['mapping']}")
    out = Results(f.times([i], False, step=len(to), after=len(to) - 1)[0] for i in to)
    return out if len(out) > 1 else out[0]


def _whole(text):
    if not text.isdigit():
        raise ValueError(f"the number {text}")
    return int(text)


def _layout(o):
    w, x, h = o.get("layout", "6x5").partition("x")
    w, h = _whole(w), _whole(h)
    if not 0 < w * h <= 256:
        raise ValueError(f"the layout {o['layout']}")
    return w, h


def _tile(f, o):
    cols, rows = _layout(o)
    n = _int(o, "nb_frames", 0, 0, 2 ** 31 - 1) or cols * rows
    margin, padding = _int(o, "margin", 0, 0, 1024), _int(o, "padding", 0, 0, 1024)
    if n > cols * rows or _int(o, "overlap", 0, 0, 2 ** 31 - 1) or _int(o, "init_padding", 0, 0, 2 ** 31 - 1):
        raise ValueError("overlap, init_padding, or more frames than places")
    if n < cols * rows and not (margin or padding):
        raise ValueError("places that nothing is written to")
    c, (sw, sh) = base.fill(f, colour(o.get("color", "black"))), f.sub[-1]
    at = [(margin + (f.w + padding) * (i % cols), margin + (f.h + padding) * (i // cols)) for i in range(n)]
    if any(x % (1 << sw) or y % (1 << sh) for x, y in at) or f.w % (1 << sw) or f.h % (1 << sh):
        raise ValueError("odd positions")
    w, h = ((s + padding) * k - padding + 2 * margin for s, k in ((f.w, cols), (f.h, rows)))
    fs = f.times(range(n), False, step=n, after=n - 1, full=True)
    out = fs[0]
    for p, (a, b) in enumerate(f.sub):
        out.on([p], "pad", x=at[0][0] >> a, y=at[0][1] >> b, width=-(-w >> a), height=-(-h >> b), value=c[p])
        for (x, y), g in zip(at[1:], fs[1:]):
            out.on([p], "overlay", others=[g], x=x >> a, y=y >> b)
    out.w, out.h = w, h
    return out


def _untile(f, o):
    cols, rows = _layout(o)
    sw, sh = f.sub[-1]
    if f.w % (cols << sw) or f.h % (rows << sh):
        raise ValueError(f"{f.w}x{f.h} is no multiple of {cols}x{rows}")
    out, w, h = Results(), f.w // cols, f.h // rows
    for i in range(cols * rows):
        g = f.fork()
        for own, (a, b) in zip(g.lines, f.sub):
            own.append(f"crop {i // cols * h >> b} {i % cols * w >> a} {h >> b} {w >> a}")
        g.w, g.h = w, h
        out.append(g)
    return out if len(out) > 1 else out[0]


# --- frames taken out, again or in another order

def _trim(f, o):
    if not set(o) <= {"start_frame", "end_frame"}:
        raise ValueError("times")
    first, end = (_int(o, k, -1, -1, 2 ** 31 - 1) if k in o else d for k, d in (("start_frame", 0), ("end_frame", 2 ** 31 - 1)))
    if first < 0 or end < 0:
        raise ValueError("a frame number of -1")
    f.reorder("trim", first, max(first, end))
    return f


def _tpad(f, o):
    before, after = _int(o, "start", 0, 0, 1024), _int(o, "stop", 0, -1, 1024)
    modes = {"add": "add", "0": "add", "clone": "clone", "1": "clone"}
    start_mode, stop_mode = (_choice(o, k, "add", modes) for k in ("start_mode", "stop_mode"))
    if after < 0:
        raise ValueError("frames without end")
    if before and start_mode != "clone" or after and stop_mode != "clone":
        raise ValueError("frames of one colour: only mode=clone")
    f.reorder("tpad", before, after)
    return f


def _loop(f, o):
    times, size, start = _int(o, "loop", 0, -1, 1024), _int(o, "size", 0, 0, 32767), _int(o, "start", 0, -1, 2 ** 31 - 1)
    if times < 0 or start < 0:
        raise ValueError("a loop without end, or one by the time")
    if times and size:
        f.reorder("loop", times, size, max(start - 1, 0))  # 6.1.1 counts the frame before it asks whether it is the first
    return f


def _reverse(f, o):
    f.reorder("reverse")
    return f


def _random(f, o):
    size, seed = _int(o, "frames", 30, 2, 512), _int(o, "seed", -1, -1, 2 ** 32 - 1)
    if seed < 0:
        raise ValueError("without a seed the order is another one every time")
    f.reorder("random", seed, size)
    return f


_OF_N = {"not": 1, "mod": 2, "eq": 2, "gt": 2, "gte": 2, "lt": 2, "lte": 2, "between": 3}


def _periodic(text):
    """For an expression of n that says which frames `select` keeps: (from which frame on it repeats, after how many frames).
    Such are numbers, mod(n, k), comparisons of n with numbers, and what is made of these without n itself."""
    pieces = re.findall(r"\s*(\d+|[a-z]+|.)", text)
    head, period = 0, 1

    def take(*want):
        nonlocal at
        if at < len(pieces) and (not want or pieces[at] in want):
            at += 1
            return pieces[at - 1]
        raise ValueError(f"the expression '{text}'")

    def value():
        """"n", a number, or None for what is some other periodic thing."""
        v = term()
        while at < len(pieces) and pieces[at] in ("+", "*", "-"):
            take()
            if "n" in (v, term()):
                raise ValueError(f"the expression '{text}': n alone does not repeat")
            v = None
        return v

    def term():
        nonlocal head, period
        t = take()
        if t == "n":
            return t
        if t.isdigit():
            return int(t)
        if t == "(":
            v = value()
            take(")")
            return v
        if t not in _OF_N:
            raise ValueError(f"the expression '{text}': {t}")
        take("(")
        args = [value()]
        while take(",", ")") == ",":
            args.append(value())
        if len(args) != _OF_N[t]:
            raise ValueError(f"the expression '{text}'")
        if "n" in args:
            others = args[1:]
            if args[0] != "n" or not all(isinstance(a, int) and a <= 4096 for a in others) or t == "not":
                raise ValueError(f"the expression '{text}': what it says of n does not repeat")
            if t == "mod":
                if not others[0]:
                    raise ValueError("mod(n,0)")
                period = math.lcm(period, others[0])
            else:
                head = max(head, max(others) + 1)
        return None
    at = 0
    if value() == "n" or at != len(pieces):
        raise ValueError(f"the expression '{text}'")
    return head, period


def _select(f, o):
    if _int(o, "outputs", 1, 1, 2 ** 31 - 1) != 1:
        raise ValueError("more than one output")
    text = o.get("expr", "1")
    head, period = _periodic(text)
    if period > 1024:
        raise ValueError(f"a period of {period} frames")
    kept = Expression(text, ["n"])
    prefix, rest = ([v - at for v in range(at, at + n) if kept({"n": float(v)}) != 0] for at, n in ((0, head), (head, period)))
    f.reorder("select", head, period, ".".join(map(str, prefix)), ".".join(map(str, rest)))
    return f


def _interleave(fs, o):
    """A frame of each input in turn: of two with one time, the one of the earlier input comes first."""
    _alike(fs)
    return Results(f.fork() for f in fs)


# The transitions of xfade by their numbers
_XFADES = """fade wipeleft wiperight wipeup wipedown slideleft slideright slideup slidedown circlecrop rectcrop distance fadeblack fadewhite
radial smoothleft smoothright smoothup smoothdown circleopen circleclose vertopen vertclose horzopen horzclose dissolve pixelize diagtl diagtr
diagbl diagbr hlslice hrslice vuslice vdslice hblur fadegrays wipetl wipetr wipebl wipebr squeezeh squeezev zoomin fadefast fadeslow hlwind
hrwind vuwind vdwind coverleft coverright coverup coverdown revealleft revealright revealup revealdown""".split()


def _duration(o, key, default):
    """A duration as ffmpeg writes it: seconds, or with s, ms or us."""
    m = re.fullmatch(r"(-?(?:\d+(?:\.\d*)?|\.\d+))(s|ms|us)?", o.get(key, default))
    if not m:
        raise ValueError(f"the {key} {o[key]}: seconds, or a number with s, ms or us")
    return int(fractions.Fraction(m[1]) * {"ms": 1000, "us": 1}.get(m[2], 10 ** 6))


def _two(fs):
    """Two frames of two videos, of one size and format."""
    if len(fs) != 2:
        raise ValueError("two inputs")
    a, b = fs
    if a.sources == b.sources:
        raise ValueError("its inputs must be two videos (-i), not one that is split")
    _alike(fs)
    for f in fs:
        f.flush()
    return a, b


def _either(a, b):
    """A frame of the second video where the model's number is not 0, else of the first."""
    out = a.fork()
    outs = [out._name() for _ in out.names]
    out._node("either", [*a.names, *b.names, "n"], outs)
    out.names = outs
    return out


def _xfade(fs, o):
    name, expr = o.get("transition", "fade"), o.get("expr")
    name = {str(i): v for i, v in enumerate(_XFADES)}.get(name, "custom" if name == "-1" else name)
    if name in xfade.REFUSED or expr is not None:
        raise ValueError(f"the transition {name}: {xfade.REFUSED.get(name, 'an expression')}")
    if name not in xfade.TRANSITIONS:
        raise ValueError(f"the transition {name}: there is no such one")
    a, b = _two(fs)
    if not a.timing:
        raise ValueError("the times of the frames are not known")
    step, tps = a.timing
    offset, duration = (_duration(o, k, d) * tps / 10 ** 6 for k, d in (("offset", "0"), ("duration", "1")))
    # av_rescale_q: halves away from 0
    offset, duration = (int(math.floor(abs(v) + fractions.Fraction(1, 2))) * (-1 if v < 0 else 1) for v in (offset, duration))
    if duration <= 0:
        raise ValueError("a duration of no time")
    first = max(0, -(-offset // step))
    last = (offset + duration) // step + 1
    if last - first >= 4096:
        raise ValueError("a transition of more than 4096 frames")
    progress = [float(np.clip(f32(1) - f32(n * step - offset) / f32(duration), 0, 1)) for n in range(first, last + 1)]
    if xfade.reads_outside(name, progress, (a.h, a.w)):
        raise ValueError(f"{name}: its first frame, at progress 1, reads memory beside the frame (the offset is a whole number of frames)")
    a.syncs.append(("xfade", first, last))
    out = a.fork()
    outs = [out._name() for _ in out.names]
    out._node("xfade", [*a.names, *b.names, "n"], outs, transition=name, first=first, last=last, progress=progress, rgb=int("r" in a.comps))
    out.names = outs
    return out


def _concat(fs, o):
    a, b = _two(fs)
    a.syncs.append(("concat",))
    return _either(a, b)


def _freezeframes(fs, o):
    """Frames `first` to `last` are the frame `replace` of the second input: of another video, or of the same one (split)."""
    first, last, replace = (_int(o, k, 0, 0, 2 ** 31 - 1) for k in ("first", "last", "replace"))
    if len(fs) != 2:
        raise ValueError("two inputs")
    if fs[0].sources != fs[1].sources:
        a, b = _two(fs)
        a.syncs.append(("freeze", first, last, replace))
        return _either(a, b)
    for f in fs:
        f.flush()
    a, b = fs
    if (a.fmt, a.w, a.h, a.names, a.full, a.matrix) != (b.fmt, b.w, b.h, b.names, b.full, b.matrix):
        raise ValueError("its inputs must be the same video (split), with no filter between")
    out = a.fork()
    out.reorder("freeze", first, last, replace)
    return out


def _lagfun(f, o):
    decay = float(f32(_float(o, "decay", .95, 0, 1)))
    bits = _int(o, "planes", 15, 0, 15)
    ages = len(lagfun_table(decay)[0])
    if ages > 4096:
        raise ValueError(f"decay={decay:.6g}: more than 4096 ages of a pixel to tell apart")
    for p in range(len(f.sub)):
        if bits >> p & 1:
            states = [f.state(f.size(p)) for _ in range(1 + (ages > 1) + (ages > 256))]
            f.flush()
            out = f._name()
            f._node("lagfun", [f.names[p], *(a for a, _ in states)], [out, *(b for _, b in states)], decay=decay)
            f.names[p] = out
    return f


def _photosensitivity(f, o):
    n = _int(o, "frames", 30, 2, 240)
    skip = _int(o, "skip", 1, 1, 1024)
    mult = float(f32(_float(o, "threshold", 1, .1, 3.4e38)))
    bypass = int(switch(o.get("bypass", "0")))
    # vf_photosensitivity.c: int * float, / 128, cut off
    threshold = f32(8 * 8 * 4 * 256 * n) * f32(mult) / f32(128)
    if not threshold < 2 ** 30:
        raise ValueError(f"a threshold of {float(threshold):g}: 2^30 or more")
    h, w = f.size(0)
    if w * h >= 2 ** 23:
        raise ValueError(f"{w}x{h}: 2^23 pixels or more")
    last = [f.state((h, w)) for _ in range(3)]
    ages = [f.state((1, n - 1)) for _ in range(2)]
    seen = f.state((1, 1))
    states = [*last, *ages, seen]
    f.flush()
    outs = [f._name() for _ in range(3)]
    f._node("photosensitivity", [*f.names, *(a for a, _ in states)], [*outs, *(b for _, b in states)],
            frames=n, threshold=int(threshold), skip=skip, bypass=bypass)
    f.names = outs
    return f


_CHECKS = {"tout": 0, "0": 0, "vrep": 1, "1": 1, "brng": 2, "2": 2}


def _signalstats(f, o):
    if "out" not in o or o["out"] == "-1":
        raise ValueError("without out it only measures, and the pixels stay as they are")
    out = _choice(o, "out", "brng", _CHECKS)
    r, g, b, _ = colour(o.get("c", "yellow"))
    paint = [(66 * r + 129 * g + 25 * b + 128 >> 8) + 16, (-38 * r - 74 * g + 112 * b + 128 >> 8) + 128, (112 * r - 94 * g - 18 * b + 128 >> 8) + 128]
    f.flush()
    outs = [f._name() for _ in range(3)]
    f._node("signalstats", f.names, outs, check=out, shift=list(f.sub[1]), colour=paint)
    f.names = outs
    return f


def _backgroundkey(f, o):
    threshold, similarity, blend = (float(f32(_float(o, k, d, 0, 1))) for k, d in (("threshold", .08), ("similarity", .1), ("blend", 0)))
    sw, sh = f.sub[1]
    h, w = f.size(0)
    # vf_backgroundkey.c: int64 * float
    most = (w * h + 2 * (w >> sw) * (h >> sh)) * 255
    states = [f.state(f.size(p)) for p in range(3)] + [f.state((1, 1))]
    f.flush()
    out = f._name()
    f._node("backgroundkey", [*f.names[:3], *(a for a, _ in states)], [out, *(b for _, b in states)], shift=[sw, sh],
            least=int(f32(765) * f32(similarity)), blend=blend, limit=float(f32(most) * f32(threshold)))
    f.names = [*f.names[:3], out]
    return f


def _remap_fill(f, rgba):
    """vf_remap.c: the colour of the pixels that are not mapped, for each component."""
    r, g, b, a = rgba
    if "r" in f.comps:
        return [dict(zip("rgba", rgba))[c] for c in f.comps]

    def fix(x):
        return int(x * 1024 + .5)
    yuv = [fix(.21260 * 219 / 255) * r + fix(.71520 * 219 / 255) * g + fix(.07220 * 219 / 255) * b + 512 + (16 << 10) >> 10,
           (-fix(.11457 * 224 / 255) * r - fix(.38543 * 224 / 255) * g + fix(.5 * 224 / 255) * b + 511 >> 10) + 128,
           (fix(.5 * 224 / 255) * r - fix(.45415 * 224 / 255) * g - fix(.04585 * 224 / 255) * b + 511 >> 10) + 128]
    return [*yuv, a][:len(f.comps)]


def _remap(fs, o):
    if len(fs) != 3:
        raise ValueError("three inputs")
    source, x, y = fs
    gray = _choice(o, "format", "color", {"color": 0, "0": 0, "gray": 1, "1": 1})
    wanted = ("gray",) if gray else ("yuv444p", "yuva444p", "rgb24", "bgr24", "argb", "abgr", "rgba", "bgra", "gbrp", "gbrap")
    if source.fmt not in wanted:
        raise ValueError(f"remap would convert {source.fmt}")
    if x.fmt != "gray16le" or y.fmt != "gray16le":
        raise ValueError(f"the maps must be gray16le, not {x.fmt} and {y.fmt}")
    if (x.w, x.h) != (y.w, y.h):
        raise ValueError("the two maps must be of one size")
    if x.sources != source.sources or y.sources != source.sources:
        if source.sources != frozenset({0}):
            raise ValueError("the source must be of the first input")
    for f in fs:
        f.flush()
    out = source.fork()
    out._be(source.fmt, x.w, x.h)
    outs = [out._name() for _ in source.names]
    out._node("remap", [*source.names, *x.names, *y.names], outs, fill=_remap_fill(source, colour(o.get("fill", "black"))))
    out.names = outs
    return out


# --- frames taken out by what is in them

def _by_content(f, *op):
    """The operation is done on the frames as they come in: the filters before it must not have changed them."""
    f.flush()
    fmt, w, h = f.first
    untouched = ["x"] if len(f.sub) == 1 else [f"x{p}" for p in range(len(f.sub))]
    if f.view or f.states or (f.fmt, f.w, f.h) != ("gray" if fmt == "gray8" else fmt, w, h) or f.names != untouched:
        raise ValueError("behind a filter: it must be the first one that changes the video or takes frames out")
    f.reorder(*op)
    return f


def _mpdecimate(f, o):
    hi, lo = (_int(o, k, 64 * n, -2 ** 31, 2 ** 31 - 1) for k, n in (("hi", 12), ("lo", 5)))
    most, keep = _int(o, "max", 0, -2 ** 31, 2 ** 31 - 1), _int(o, "keep", 0, 0, 2 ** 31 - 1)
    return _by_content(f, "mpdecimate", hi, lo, most, keep, float(f32(_float(o, "frac", .33, 0, 1))))


def _decimate(f, o):
    cycle = _int(o, "cycle", 5, 2, 25)
    bx, by = (_int(o, k, 32, 4, 512) for k in ("blockx", "blocky"))
    if bx & bx - 1 or by & by - 1:
        raise ValueError("blockx and blocky must be powers of two")
    if switch(o.get("ppsrc", "0")) or switch(o.get("mixed", "0")):
        raise ValueError("ppsrc, or mixed (frames that are not at equal times)")
    if not f.timing:
        raise ValueError("the times of the frames are not known here")
    sw, sh = f.sub[min(1, len(f.sub) - 1)]  # of the chroma, not of an alpha plane
    return _by_content(f, "decimate", cycle, float(_float(o, "dupthresh", 1.1, 0, 100)), float(_float(o, "scthresh", 15, 0, 100)),
                       bx, by, int(switch(o.get("chroma", "1"))), sw, sh)


def _thumbnail(f, o):
    n = _int(o, "n", 100, 2, 1000)
    return _by_content(f, "thumbnail", n, int(f.fmt in ("argb", "abgr")))


def _streamselect(fs, o):
    order = o.get("map", "").split()
    if len(order) != 1:
        raise ValueError("6.1.1 aborts with more than one output, and makes none without a map")
    if any(not v.isdigit() or int(v) >= len(fs) for v in order):
        raise ValueError(f"the map {o.get('map')}")
    _alike(fs)
    return fs[int(order[0])].fork()


_YADIF = {"send_frame": 0, "0": 0, "send_field": 1, "1": 1, "send_frame_nospatial": 2, "2": 2, "send_field_nospatial": 3, "3": 3}
_BWDIF = {k: v for k, v in _YADIF.items() if v < 2}
FILTERS = {
    "tmix": (ALL, ["frames", "weights", "scale", "planes"], one(_tmix)),
    "tmedian": (PLANAR, ["radius", "planes", "percentile"], one(_tmedian)),
    "tblend": (PLANAR, base.FILTERS["blend"][1][:-3], one(_with_previous(base._blend))),
    "tlut2": (PLANAR, base.FILTERS["lut2"][1][:4], one(_with_previous(base._lut2))),
    "amplify": (PLANAR, ["radius", "factor", "threshold", "tolerance", "low", "high", "planes"], one(_amplify)),
    "tmidequalizer": (("gray", *P4, "yuva420p", "yuva422p", "yuva444p", "gbrp", "gbrap"), ["radius", "sigma", "planes"], one(_tmidequalizer)),
    "framerate": (("yuv420p", "yuv422p", "yuv440p", "yuv444p"), ["fps", "interp_start", "interp_end", "scene", "flags"], one(_framerate)),
    "atadenoise": (PLANAR, ["0a", "0b", "1a", "1b", "2a", "2b", "s", "p", "a", "0s", "1s", "2s"], one(_atadenoise)),
    "deflicker": (("gray", *P4, "yuva420p", "yuva422p", "yuva444p"), ["size/s", "mode/m", "bypass"], one(_deflicker)),
    "dedot": (P4, ["m", "lt", "tl", "tc", "ct"], one(_dedot)),
    "yadif": (PLANAR, ["mode", "parity", "deint"], one(_deinterlace("yadif", _YADIF, "0"))),
    "bwdif": (PLANAR, ["mode", "parity", "deint"], one(_deinterlace("bwdif", _BWDIF, "1"))),
    "w3fdif": (PLANAR, ["filter", "mode", "parity", "deint"], one(_deinterlace("w3fdif", {"frame": 0, "0": 0, "field": 1, "1": 1}, "1"))),
    "kerndeint": (("yuv420p",), ["thresh", "map", "order", "sharp", "twoway"], one(_kerndeint)),
    "phase": (PLANAR, ["mode"], one(_phase)),
    "weave": (ALL, ["first_field"], one(_weave)), "doubleweave": (ALL, ["first_field"], one(_doubleweave)),
    "separatefields": (ALL, [], one(_separatefields)),
    "tinterlace": (("gray", *P4), ["mode", "flags"], one(_tinterlace)),
    "interlace": (("gray", *P4), ["scan", "lowpass"], one(_interlace)),
    "telecine": (ALL, ["first_field", "pattern"], one(_telecine)),
    "detelecine": (ALL, ["first_field", "pattern", "start_frame"], one(_detelecine)),
    "framestep": (ALL, ["step"], one(_framestep)),
    "setpts": (ALL, ["expr"], one(_setpts)),
    "fps": (ALL, ["fps", "start_time", "round", "eof_action"], one(_fps)),
    "minterpolate": (("gray", *P4, "yuva420p", "yuva422p", "yuva444p"), ["fps", "mi_mode", "scd", "scd_threshold"], one(_minterpolate)),
    "fieldhint": (("gray", *P4, "rgb24", "bgr24", "gbrp", "gbrap", "yuva420p", "yuva422p", "yuva444p"), ["hint", "mode"], one(_fieldhint)),
    "fieldmatch": (("yuv420p", "yuv422p", "yuv444p"), ["order", "mode", "ppsrc", "field", "mchroma", "y0", "y1", "combmatch", "combdbg"], one(_fieldmatch)),
    "zoompan": (("gray", *P4, "gbrp"), ["zoom/z", "x", "y", "d", "s", "fps"], one(_zoompan)),
    "fade": (_FADED, ["type/t", "start_frame/s", "nb_frames/n", "alpha", "start_time/st", "duration/d", "color/c"], one(_fade)),
    "shuffleframes": (ALL, ["mapping"], one(_shuffleframes)),
    "tile": (ALL, ["layout", "nb_frames", "margin", "padding", "color", "overlap", "init_padding"], one(_tile)),
    "untile": (ALL, ["layout"], one(_untile)),
    "trim": (ALL, ["start", "end", "start_pts", "end_pts", "duration", "start_frame", "end_frame"], one(_trim)),
    "tpad": (ALL, ["start", "stop", "start_mode", "stop_mode"], one(_tpad)),
    "loop": (ALL, ["loop", "size", "start"], one(_loop)),
    "reverse": (ALL, [], one(_reverse)),
    "random": (ALL, ["frames", "seed"], one(_random)),
    "select": (ALL, ["expr/e", "outputs/n"], one(_select)),
    "interleave": (ALL, ["nb_inputs/n"], _interleave),
    "streamselect": (ALL, ["inputs", "map"], _streamselect),
    "freezeframes": (ALL, ["first", "last", "replace"], _freezeframes),
    "xfade": (("yuv444p", "yuva444p", "gbrp", "gbrap", "gray"), ["transition", "duration", "offset", "expr"], _xfade),
    "concat": (ALL, ["n", "v", "a", "unsafe"], _concat),
    "mpdecimate": ((*P4, "yuva420p", "yuva422p", "yuva444p", "gbrp"), ["max", "keep", "hi", "lo", "frac"], one(_mpdecimate)),
    "decimate": (("gray", *P4, "yuva420p", "yuva422p", "yuva444p"), ["cycle", "dupthresh", "scthresh", "blockx", "blocky", "ppsrc", "chroma", "mixed"], one(_decimate)),
    "thumbnail": ((*(f for f in ALL if f != "gray"), *base.RGBA, "yuva420p", "yuva422p", "yuva444p"), ["n"], one(_thumbnail)),
    "lagfun": (PLANAR, ["decay", "planes"], one(_lagfun)),
    "backgroundkey": (("yuva420p", "yuva422p", "yuva444p", "gbrap"), ["threshold", "similarity", "blend"], one(_backgroundkey)),
    "photosensitivity": (("rgb24", "bgr24"), ["frames/f", "threshold/t", "skip", "bypass"], one(_photosensitivity)),
    "signalstats": (("yuv420p", "yuv422p", "yuv444p", "yuv440p"), ["stat", "out", "c/color"], one(_signalstats)),
    "remap": ((*base.RGBA, "rgb24", "bgr24", "gbrp", "gbrap", "gray", "yuv444p", "yuva444p", "gray16le"), ["format", "fill"], _remap),
}
