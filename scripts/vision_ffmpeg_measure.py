"""The filters of ffmpeg 6.1.1 that measure: the picture goes through as it is, and what the filter says of it is printed.

The pixels are read by the model (scripts/vision_filters_measure.py), which writes what it finds, for each frame, into images that
are kept like those that go from one frame to the next (Frame.state). Who runs the model reads them after each frame and hands them
to the Report of the filter, whose lines are those that ffmpeg logs.
"""
import json
import math
import re

import numpy as np

from vision_ffmpeg_filters import P4, YUVA, _float, _int, switch
from vision_ffmpeg_text import number

PLANAR = ("gray", "gbrp", *P4, "gbrap", *YUVA)
PACKED = ("rgb24", "bgr24", "rgba", "bgra", "argb", "abgr")
# the filters of two videos, whose states may be those of a graph of several ("more": their further planes)
PAIRS = ("psnr", "identity", "msad", "ssim", "corr", "vif", "more")
_TAPS = [round(float(np.float32(v)) * 32768) for v in (0.054488685, 0.244201342, 0.402619947, 0.244201342, 0.054488685)]


def _whole(f, name):
    """Only of frames as the video has them: what is printed counts them."""
    if f.timed or f.several or f.view or f.window != type(f.window)():
        raise ValueError(f"{name}: behind a filter over time")


def _time(f, name):
    """(ticks between two frames, numerator and denominator of the time base)"""
    if not f.timing:
        raise ValueError(f"{name}: the times of the frames are not known")
    step, per = f.timing
    return {"step": step, "tb": [per.denominator, per.numerator]}


def _measure(f, report, states, node, inputs, info, **attrs):
    """A node `node` over `inputs` whose results are the values of new states of these sizes, and the report that reads them."""
    at = len(f.states)
    made = [f.state(size) for size in states]
    f._node(node, inputs, [new for _, new in made], **attrs)
    f.reports.append({"kind": report, "at": at, "n": len(made), **info})
    return made


def _planes_of(f):
    """The letters that ffmpeg names the planes by, and the plane of each."""
    if "r" in f.comps:
        letters = [c for c in "rgba" if c in f.comps]
        return "".join(letters).upper(), [f.comps.index(c) for c in letters]
    n = len(f.sub)
    return "YUVA"[:n], list(range(n))


def _pair(name, fs):
    a, b = fs[0], fs[1]
    _whole(a, name)
    if (a.fmt, a.w, a.h) != (b.fmt, b.w, b.h):
        raise ValueError(f"{name}: of two videos of one size and format")
    a.flush()
    b.flush()
    letters, order = _planes_of(a)
    return a, b, {"letters": letters, "order": order, "planes": [a.size(p) for p in range(len(a.sub))]}


def _difference(name, kind):
    def add(fs, _):
        a, b, info = _pair(name, fs)
        for p, (h, _w) in enumerate(info["planes"]):
            _measure(a, name if not p else "more", [(h, 4)], "rowdiff", [a.names[p], b.names[p]], info if not p else {}, kind=kind)
        return a
    return add


def _ssim(fs, _):
    a, b, info = _pair("ssim", fs)
    for p, (h, w) in enumerate(info["planes"]):
        if h < 8 or w < 8:
            raise ValueError(f"ssim: a plane of {w}x{h}")
        _measure(a, "ssim" if not p else "more", [(h // 4, 4 * (w // 4))] * 4, "blocks", [a.names[p], b.names[p]], info if not p else {})
    return a


def _counted(f, name, level, below, info):
    h, w = f.size(0)
    f.flush()
    _measure(f, name, [(h, 4), (4, w)], "counts", [f.names[0]], {"w": w, "h": h, **info}, level=level, below=below)


def _blackdetect(f, o):
    _whole(f, "blackdetect")
    d = _float(o, "d", 2, 0, 1e300)
    pic, pix = _float(o, "pic_th", .98, 0, 1), _float(o, "pix_th", .1, 0, 1)
    level = int(pix * 255 if f.full else 16 + pix * 219)
    _counted(f, "blackdetect", level, 1, {"d": d, "ratio": pic, **_time(f, "blackdetect")})


def _bbox(f, o):
    _whole(f, "bbox")
    _counted(f, "bbox", _int(o, "min_val", 16, 0, 255), 0, _time(f, "bbox"))


def _cropdetect(f, o):
    _whole(f, "cropdetect")
    if o.get("mode", "black") not in ("black", "0"):
        raise ValueError("cropdetect: mode=mvedges needs the motion vectors of the decoder")
    limit = float(np.float32(_float(o, "limit", 24 / 255, 0, 65535)))
    info = {"limit": limit, "round": _int(o, "round", 16, 0, 2 ** 30), "skip": _int(o, "skip", 2, 0, 2 ** 30),
            "reset": _int(o, "reset" if "reset" in o else "reset_count", 0, 0, 2 ** 30), "outliers": _int(o, "max_outliers", 0, 0, 2 ** 30),
            "of": 3 if f.fmt in PACKED else 1, **_time(f, "cropdetect")}
    h, w = f.size(0)
    f.flush()
    _measure(f, "cropdetect", [(h, 4), (4, w)], "sums", f.names[:info["of"]], {"w": w, "h": h, **info})


def _every(f, name):
    """The planes that scene_sad compares, which are those that ffmpeg has bytes of."""
    _whole(f, name)
    f.flush()
    for p, (_, sh) in enumerate(f.sub):
        if f.h % (1 << sh):
            raise ValueError(f"{name}: {f.h} rows of {f.fmt}")
    return [f.size(p) for p in range(len(f.sub))]


def _scdet(f, o):
    if switch(o.get("sc_pass", "0")):
        raise ValueError("scdet: sc_pass keeps the frames by what is in them")
    threshold = _float(o, "threshold" if "threshold" in o else "t", 10, 0, 100)
    sizes = _every(f, "scdet")
    if f.fmt not in PACKED:
        sizes = sizes[:1]  # of YUV, only the brightness
    n, at = len(sizes), len(f.states)
    rows = [f.state((h, 4)) for h, _ in sizes]
    last = [f.state(size) for size in sizes]
    f._node("framesad", [*f.names[:n], *(a for a, _ in last)], [b for _, b in (*rows, *last)])
    f.reports.append({"kind": "scdet", "at": at, "n": n, "threshold": threshold, "count": sum(h * w for h, w in sizes), **_time(f, "scdet")})


def _noise(text):
    m = re.fullmatch(r"(.*?)dB", text)
    v = 10 ** (number(m[1]) / 20) if m else number(text)
    if not 0 <= v <= 1:
        raise ValueError(f"freezedetect: a noise of {v:g}")
    return v


def _freezedetect(f, o):
    noise = _noise(o.get("noise", "0.001"))
    seconds = _float(o, "duration", 2, 0, 1e9)
    sizes = _every(f, "freezedetect")
    count = sum(h * w for h, w in sizes)
    if count * 255 >= 2 ** 31:
        raise ValueError(f"freezedetect: {f.w}x{f.h}, more than 2^31 in a sum")
    most = int(noise * count * 256)  # the largest sum whose mean is not above the noise, in double
    while (most + 1) / count / 256 <= noise:
        most += 1
    while most >= 0 and most / count / 256 > noise:
        most -= 1
    at = len(f.states)
    flag = f.state((1, 1))
    kept = [f.state(size) for size in sizes]
    seen = f.state((1, 1))
    f._node("freeze", [*f.names, *(a for a, _ in kept), seen[0]], [b for _, b in (flag, *kept, seen)], most=most)
    f.reports.append({"kind": "freezedetect", "at": at, "n": 1, "duration": round(seconds * 1000000), **_time(f, "freezedetect")})


def _vmafmotion(f, o):
    _whole(f, "vmafmotion")
    h, w = f.size(0)
    if w < 3 or h < 3:
        raise ValueError(f"vmafmotion: {w}x{h}")
    f.flush()
    at = len(f.states)
    rows = f.state((h, 4))
    low, high = f.state((h, w)), f.state((h, w))
    f._node("motion", [f.names[0], low[0], high[0]], [b for _, b in (rows, low, high)], taps=_TAPS)
    f.reports.append({"kind": "vmafmotion", "at": at, "n": 1, "pixels": w * h})


def _hand(f, name, planes, info):
    """The planes of the frame, by their numbers, handed to the report: its arithmetic (float sums) is in Python (numpy)."""
    f.flush()
    sizes = [f.size(p) for p in planes]
    _measure(f, name, sizes, "hand", [f.names[p] for p in planes], {"planes": sizes, **info})


def _idet(f, o):
    _whole(f, "idet")
    if _int(o, "analyze_interlaced_flag", 0, 0, 2 ** 31 - 1):
        raise ValueError("idet: analyze_interlaced_flag changes which frames are marked")
    info = {k: _float(o, k, d, -1, 3.4e38) for k, d in (("intl_thres", 1.04), ("prog_thres", 1.5), ("rep_thres", 3.0))}
    _float(o, "half_life", 0, -1, 2 ** 31 - 1)  # only of the metadata
    f.flush()
    sizes = [f.size(p) for p in range(len(f.sub))]
    at = len(f.states)
    sums = [f.state((h - 4, 7 * 4)) for h, _ in sizes if h >= 5]
    last = [f.state(size) for size in sizes]
    before = [f.state(size) for size in sizes]
    count = f.state((1, 1))
    f._node("idet", [*f.names, *(a for a, _ in last), *(a for a, _ in before), count[0]],
            [b for _, b in (*sums, *last, *before, count)])
    f.reports.append({"kind": "idet", "at": at, "n": len(sums), "heights": [h for h, _ in sizes if h >= 5], **info})
    f.field = "?"  # the frames are marked from here on, each by what is in it


def _siti(f, o):
    _whole(f, "siti")
    if not switch(o.get("print_summary", "0")):
        return  # nothing is printed
    h, w = f.size(0)
    if w < 3 or h < 3:
        raise ValueError(f"siti: {w}x{h}")
    f.flush()
    _measure(f, "siti", [(h, w), (h - 2, 3 * (w - 2))], "siti", [f.names[0]], {"size": [h, w]}, full=int(bool(f.full)))


def _blurdetect(f, o):
    _whole(f, "blurdetect")
    if _int(o, "planes", 1, 0, 15) != 1:
        raise ValueError("blurdetect: only planes=1 (the first plane)")
    low, high = (float(np.float32(_float(o, k, float(np.float32(d / 255)), 0, 1))) for k, d in (("low", 15), ("high", 30)))
    h, w = f.size(0)
    bw, bh = (_int(o, k, -1, -1, 2 ** 31 - 1) for k in ("block_width", "block_height"))
    if bw < 1 or bh < 1:
        bw, bh = w, h
    if w < 3 or h < 3 or bw > w or bh > h:
        raise ValueError(f"blurdetect: blocks of {bw}x{bh} in {w}x{h}")
    f.flush()
    _measure(f, "blurdetect", [(h, w)] * 3, "blur", [f.names[0]],
             {"size": [h, w], "radius": _int(o, "radius", 50, 1, 100), "pct": _int(o, "block_pct", 80, 1, 100), "bw": bw, "bh": bh},
             low=int(low * 255 + .5), high=int(high * 255 + .5))


def _blockdetect(f, o):
    _whole(f, "blockdetect")
    mask = _int(o, "planes", 1, 0, 15)
    planes = [p for p in range(len(f.sub)) if mask >> p & 1]
    if not planes:
        raise ValueError("blockdetect: no plane")
    _hand(f, "blockdetect", planes, {"least": _int(o, "period_min", 3, 2, 32), "most": _int(o, "period_max", 24, 2, 64), "size": f.w * f.h})


def _blackframe(f, o):
    _whole(f, "blackframe")
    amount = _int(o, "amount", 98, 0, 100)
    level = _int(o, "threshold" if "threshold" in o else "thresh", 32, 0, 255)
    _counted(f, "blackframe", level - 1, 1, {"amount": amount, **_time(f, "blackframe")})


def _corr(fs, _):
    a, b = fs[0], fs[1]
    _whole(a, "corr")
    if (a.fmt, a.w, a.h) != (b.fmt, b.w, b.h):
        raise ValueError("corr: of two videos of one size and format")
    a.flush()
    b.flush()
    letters, order = _planes_of(a)
    n = len(a.sub)
    sizes = [a.size(p) for p in range(n)]
    _measure(a, "corr", sizes * 2, "hand", [*a.names, *b.names], {"letters": letters, "order": order, "planes": sizes})
    return a


def _vif(fs, _):
    a, b = fs[0], fs[1]
    _whole(a, "vif")
    if (a.fmt, a.w, a.h) != (b.fmt, b.w, b.h):
        raise ValueError("vif: of two videos of one size and format")
    a.flush()
    b.flush()
    if min(a.size(0)) < 40:  # the filters of the smaller scales reflect at the sides only once
        raise ValueError(f"vif: of {a.w}x{a.h}: at least 40 each way")
    _measure(a, "vif", [a.size(0)] * 2, "hand", [a.names[0], b.names[0]], {"planes": [a.size(0)]})
    return a


def _two(f):
    return lambda fs, o: f(fs, o)


def _one(f):
    return lambda fs, o: f(fs[0], o) or fs[0]


_ALL = ("gray", "gbrp", *P4, *PACKED, *YUVA)
_YUV = ("gray", *P4, *YUVA)
# name: (formats, options, what it does to the frames of its inputs), as vision_ffmpeg_filters.FILTERS
FILTERS = {
    "psnr": (PLANAR, [], _two(_difference("psnr", "squares"))),
    "identity": (PLANAR, [], _two(_difference("identity", "equal"))),
    "msad": (PLANAR, [], _two(_difference("msad", "distances"))),
    "ssim": (("gray", "gbrp", *P4, "gbrap"), [], _two(_ssim)),  # of yuva ffmpeg leaves the alpha out before
    "blackdetect": (_YUV, ["d/black_min_duration", "pic_th/picture_black_ratio_th", "pix_th/pixel_black_th"], _one(_blackdetect)),
    "bbox": (_YUV, ["min_val"], _one(_bbox)),
    "cropdetect": (("gray", *P4, "rgb24", "bgr24"), ["limit", "round", "reset", "skip", "reset_count", "max_outliers", "mode"], _one(_cropdetect)),
    "scdet": (("gray", *P4, *PACKED), ["threshold", "sc_pass", "t", "s"], _one(_scdet)),
    "freezedetect": (_ALL, ["noise/n", "duration/d"], _one(_freezedetect)),
    "vmafmotion": (_YUV, [], _one(_vmafmotion)),
    "corr": (("gray", *P4, *YUVA, "gbrp", "gbrap"), [], _two(_corr)),
    "vif": (("gray", *P4), [], _two(_vif)),
    "idet": (_YUV, ["intl_thres", "prog_thres", "rep_thres", "half_life", "analyze_interlaced_flag"], _one(_idet)),
    "siti": (("yuv420p", "yuv422p"), ["print_summary"], _one(_siti)),
    "blurdetect": (("gray", "gbrp", *P4, "gbrap", *YUVA), ["high", "low", "radius", "block_pct", "block_width", "block_height", "planes"], _one(_blurdetect)),
    "blockdetect": (("gray", "gbrp", *P4, "gbrap", *YUVA), ["period_min", "period_max", "planes"], _one(_blockdetect)),
    "blackframe": (("gray", "yuv420p", "yuv422p", "yuv444p"), ["amount", "threshold", "thresh"], _one(_blackframe)),
}


# --- What is printed.

def _int32(rows):
    """An image of H x 4 bytes -> H numbers."""
    return np.frombuffer(rows.tobytes(), "<i4").astype(np.int64)


def _columns(cols):
    """4 x W -> W numbers."""
    return _int32(cols.T)


class _Report:
    def __init__(self, info):
        self.info, self.said, self.n = info, [], 0

    def say(self, text):
        self.said.append(f"[{self.info['kind']} @ vision] {text}")

    def frame(self, got):
        self.take(got, self.n)
        self.n += 1

    def end(self):
        """-> the lines, after the last frame."""
        if self.n:
            self.summary()
        return self.said

    def summary(self):
        pass

    # ffmpeg's time of frame n
    def pts(self, n):
        return n * self.info["step"]

    def time(self, ts):
        num, den = self.info["tb"]
        return "%.6g" % (num / den * ts)


def _db(mse, top):
    return 10 * math.log10(top * top / mse) if mse else math.inf


class _Psnr(_Report):
    def __init__(self, info):
        super().__init__(info)
        sizes = [h * w for h, w in info["planes"]]
        self.weights = [s / sum(sizes) for s in sizes]
        self.top = round(sum(255 * w for w in self.weights))
        self.total, self.each, self.least, self.most = 0.0, [0.0] * len(sizes), math.inf, -math.inf

    def take(self, got, n):
        mse = 0.0
        for p, (h, w) in enumerate(self.info["planes"]):
            one = int(_int32(got[p]).sum()) / (w * h)
            self.each[p] += one
            mse += one * self.weights[p]
        self.total += mse
        self.least, self.most = min(self.least, mse), max(self.most, mse)

    def summary(self):
        each = "".join(" %c:%f" % (c, _db(self.each[p] / self.n, 255)) for c, p in zip(self.info["letters"].lower(), self.info["order"]))
        self.say("PSNR%s average:%f min:%f max:%f" % (each, _db(self.total / self.n, self.top), _db(self.most, self.top), _db(self.least, self.top)))


class _Identity(_Report):
    """identity, and msad (vf_identity.c)."""

    def __init__(self, info):
        super().__init__(info)
        self.total, self.each, self.least, self.most = 0.0, [0.0] * len(info["planes"]), math.inf, -math.inf

    def take(self, got, n):
        score = 0.0
        for p, (h, w) in enumerate(self.info["planes"]):
            one = int(_int32(got[p]).sum()) / (w * h)
            if self.info["kind"] == "msad":
                one /= 255
            self.each[p] += one
            score += one
        score /= len(self.info["planes"])
        self.total += score
        self.least, self.most = min(self.least, score), max(self.most, score)

    def summary(self):
        each = "".join(" %c:%f" % (c, self.each[p] / self.n) for c, p in zip(self.info["letters"], self.info["order"]))
        self.say("%s%s average:%f min:%f max:%f" % (self.info["kind"], each, self.total / self.n, self.least, self.most))


class _Ssim(_Report):
    def __init__(self, info):
        super().__init__(info)
        sizes = [h * w for h, w in info["planes"]]
        self.weights = [s / sum(sizes) for s in sizes]
        self.total, self.each = 0.0, [0.0] * len(sizes)

    def plane(self, four, h, w):
        bh, bw = h // 4, w // 4
        s1, s2, ss, s12 = (np.frombuffer(v.reshape(bh, 4, bw).transpose(0, 2, 1).tobytes(), "<i4").reshape(bh, bw) for v in four)
        s1, s2, ss, s12 = (v[1:] + v[:-1] for v in (s1, s2, ss, s12))
        s1, s2, ss, s12 = (v[:, 1:] + v[:, :-1] for v in (s1, s2, ss, s12))
        c1, c2 = int(.01 * .01 * 255 * 255 * 64 + .5), int(.03 * .03 * 255 * 255 * 64 * 63 + .5)
        spread = ss * 64 - s1 * s1 - s2 * s2
        both = s12 * 64 - s1 * s2
        over = (2 * s1 * s2 + c1).astype(np.float32) * (2 * both + c2).astype(np.float32)
        under = (s1 * s1 + s2 * s2 + c1).astype(np.float32) * (spread + c2).astype(np.float32)
        v = (over / under).astype(np.float64)
        # ssim_end_line of x86 adds every fourth value by itself, and then these four
        lanes = [v[:, k::4].cumsum(axis=1)[:, -1] if v.shape[1] > k else np.zeros(len(v)) for k in range(4)]
        rows = (lanes[0] + lanes[2]) + (lanes[1] + lanes[3])
        return float(rows.cumsum()[-1]) / ((bw - 1) * (bh - 1))

    def take(self, got, n):
        all_ = 0.0
        for p, (h, w) in enumerate(self.info["planes"]):
            one = self.plane(got[4 * p:4 * p + 4], h, w)
            self.each[p] += one
            all_ += self.weights[p] * one
        self.total += all_

    def summary(self):
        def db(v, of):
            return 10 * math.log10(of / (of - v)) if abs(of - v) > 1e-9 else math.inf
        each = "".join(" %c:%f (%f)" % (c, self.each[p] / self.n, db(self.each[p], self.n)) for c, p in zip(self.info["letters"], self.info["order"]))
        self.say("SSIM%s All:%f (%f)" % (each, self.total / self.n, db(self.total, self.n)))


class _Blackdetect(_Report):
    def __init__(self, info):
        super().__init__(info)
        num, den = info["tb"]
        self.least = int(info["d"] / (num / den))
        self.start = None

    def black(self, end):
        if end - self.start >= self.least:
            self.say(f"black_start:{self.time(self.start)} black_end:{self.time(end)} black_duration:{self.time(end - self.start)}")

    def take(self, got, n):
        ratio = int(_int32(got[0]).sum()) / (self.info["w"] * self.info["h"])
        if ratio >= self.info["ratio"]:
            if self.start is None:
                self.start = self.pts(n)
        elif self.start is not None:
            self.black(self.pts(n))
            self.start = None

    def summary(self):
        if self.start is not None:
            self.black(self.pts(self.n - 1))


class _Bbox(_Report):
    def take(self, got, n):
        rows, cols = np.flatnonzero(_int32(got[0])), np.flatnonzero(_columns(got[1]))
        text = f"n:{n} pts:{self.pts(n)} pts_time:{self.time(self.pts(n))}"
        if len(rows):
            x1, x2, y1, y2 = int(cols[0]), int(cols[-1]), int(rows[0]), int(rows[-1])
            w, h = x2 - x1 + 1, y2 - y1 + 1
            text += f" x1:{x1} x2:{x2} y1:{y1} y2:{y2} w:{w} h:{h} crop={w}:{h}:{x1}:{y1} drawbox={x1}:{y1}:{w}:{h}"
        self.say(text)


class _Cropdetect(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.number = -info["skip"]
        self.forget()

    def forget(self):
        self.x1, self.y1, self.x2, self.y2 = self.info["w"] - 1, self.info["h"] - 1, 0, 0

    def find(self, mean, at, going, by, keep):
        """The first line from `at` on that is above the limit, after max_outliers more of them; `keep` if there is none."""
        outliers, last = 0, at
        while going(at):
            if mean[at] > self.limit:
                outliers += 1
                if outliers > self.info["outliers"]:
                    return last
            else:
                last = at + by
            at += by
        return keep

    def take(self, got, n):
        i = self.info
        self.number += 1
        if self.number <= 0:
            return
        if 0 < i["reset"] < self.number:
            self.forget()
            self.number = 1
        limit = np.float32(i["limit"])
        self.limit = int(np.rint(limit * np.float32(255) if limit < 1 else limit))
        rows = _int32(got[0]) // (i["w"] * i["of"])
        cols = _columns(got[1]) // (i["h"] * i["of"])
        self.y1 = self.find(rows, 0, lambda y: y < self.y1, 1, self.y1)
        self.y2 = self.find(rows, i["h"] - 1, lambda y: y > max(self.y2, self.y1), -1, self.y2)
        self.x1 = self.find(cols, 0, lambda x: x < self.x1, 1, self.x1)
        self.x2 = self.find(cols, i["w"] - 1, lambda x: x > max(self.x2, self.x1), -1, self.x2)
        x, y = (self.x1 + 1) & ~1, (self.y1 + 1) & ~1
        w, h = self.x2 - x + 1, self.y2 - y + 1
        to = i["round"] if i["round"] > 1 else 16
        to *= 1 + to % 2

        def rest(v):  # C's %, whose sign is that of v
            return int(math.fmod(v, to))
        cut = rest(w)
        w -= cut
        x += (int(cut / 2) + 1) & ~1
        cut = rest(h)
        h -= cut
        y += (int(cut / 2) + 1) & ~1
        num, den = i["tb"]
        self.say("x1:%d x2:%d y1:%d y2:%d w:%d h:%d x:%d y:%d pts:%d t:%f limit:%f crop=%d:%d:%d:%d"
                 % (self.x1, self.x2, self.y1, self.y2, w, h, x, y, self.pts(n), self.pts(n) * (num / den), i["limit"], w, h, x, y))


class _Scdet(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.last = 0.0

    def take(self, got, n):
        score = 0.0
        if n:
            sad = sum(int(_int32(rows).sum()) for rows in got)
            mafd = sad * 100. / self.info["count"] / 256
            score = float(np.float32(min(max(min(mafd, abs(mafd - self.last)), 0), 100)))
            self.last = mafd
        if score >= self.info["threshold"]:
            self.say("lavfi.scd.score: %.3f, lavfi.scd.time: %s" % (score, self.time(self.pts(n))))


class _Freezedetect(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.reference, self.frozen = None, False

    def take(self, got, n):
        frozen = bool(got[0][0, 0])
        if self.reference is not None:
            num, den = self.info["tb"]
            micro = (2 * (self.pts(n) - self.reference) * num * 1000000 + den) // (2 * den)
            if micro >= self.info["duration"]:
                if not self.frozen:
                    self.say(f"lavfi.freezedetect.freeze_start: {self.time(self.reference)}")
                if not frozen:
                    self.say("lavfi.freezedetect.freeze_duration: %.6g" % (micro * (1 / 1000000)))
                    self.say(f"lavfi.freezedetect.freeze_end: {self.time(self.pts(n))}")
                self.frozen = frozen
        if not frozen:
            self.reference = self.pts(n)


class _Vmafmotion(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.total = 0.0

    def take(self, got, n):
        if n:
            self.total += int(_int32(got[0]).sum()) * 1.0 / (self.info["pixels"] << 7)

    def summary(self):
        self.say("VMAF Motion avg: %.3f" % (self.total / self.n))


def _plane(rows, size):
    return np.frombuffer(np.asarray(rows).tobytes(), np.uint8).reshape(size).copy()


def _running(values, start=np.float32(0), axis=None):
    """C's `for ... total += v;` in float."""
    v = np.asarray(values, np.float32).ravel() if axis is None else values
    first = np.asarray(start, np.float32)[None] if axis is None else start
    return np.cumsum(np.concatenate([first, v], axis=axis or 0), axis=axis or 0, dtype=np.float32)


class _Idet(_Report):
    """vf_idet.c. The frame compared is the one before the one that arrives; the last one is compared with itself behind it."""

    def __init__(self, info):
        super().__init__(info)
        self.end_sums = None
        self.history, self.kind = [3] * 4, 3
        self.repeats, self.single, self.multi = [0] * 3, [0] * 4, [0] * 4

    def compare(self, sums):
        """sums: of each plane (rows 2..h-3 of the current frame) the sums of rows against the frame before, the one after and
        itself, and of its change from the one before (halved)."""
        alpha, gamma, delta = [0, 0], [0, 0], 0
        for prev, after, own, change in sums:
            mid = np.arange(2, 2 + len(own)) & 1
            for y in (0, 1):
                alpha[y] += int(prev[mid == y].sum())
                alpha[y ^ 1] += int(after[mid == y].sum())
                gamma[y ^ 1] += 2 * int(change[mid == y].sum())
            delta += int(own.sum())
        f = np.float32
        intl, prog, rep = (f(self.info[k]) for k in ("intl_thres", "prog_thres", "rep_thres"))
        if f(alpha[0]) > intl * f(alpha[1]):
            kind = 0
        elif f(alpha[1]) > intl * f(alpha[0]):
            kind = 1
        elif f(alpha[1]) > prog * f(delta):
            kind = 2
        else:
            kind = 3
        repeat = 1 if f(gamma[0]) > rep * f(gamma[1]) else 2 if f(gamma[1]) > rep * f(gamma[0]) else 0
        self.history = [kind, *self.history[:-1]]
        best, match = 3, 0
        for k in self.history:
            if k != 3:
                if best == 3:
                    best = k
                if k == best:
                    match += 1
                else:
                    match = 0
                    break
        if self.kind == 3:
            if match:
                self.kind = best
        elif match > 2:
            self.kind = best
        self.repeats[repeat] += 1
        self.single[kind] += 1
        self.multi[self.kind] += 1

    def take(self, got, n):
        rows = [_int32(v).reshape(h - 4, 7).T for v, h in zip(got, self.info["heights"])]
        if n:
            self.compare([r[:4] for r in rows])
        # the frame after which there is none: it is its own frame after
        self.end_sums = [(r[4], r[5], r[5], r[6]) for r in rows]

    def summary(self):
        self.compare(self.end_sums)
        self.say("Repeated Fields: Neither:%6d Top:%6d Bottom:%6d" % tuple(self.repeats))
        for name, c in (("Single", self.single), ("Multi", self.multi)):
            self.say("%s frame detection: TFF:%6d BFF:%6d Progressive:%6d Undetermined:%6d" % (name, *c))


class _Siti(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.before = None
        self.sum, self.most, self.least = [np.float32(0)] * 2, [np.float32(0)] * 2, [None] * 2

    @staticmethod
    def deviation(v):
        v = np.asarray(v, np.float32).ravel()
        mean = np.cumsum(v.astype(np.float64))[-1] / v.size
        off = (v - mean).astype(np.float32)
        return np.float32(math.sqrt(np.cumsum((off * off).astype(np.float64))[-1] / v.size))

    def take(self, got, n):
        h, w = self.info["size"]
        v = _plane(got[0], (h, w)).astype(np.int32)
        low, mid, high = _plane(got[1], (h - 2, 3, w - 2)).transpose(1, 0, 2).astype(np.int32)
        si = self.deviation(np.sqrt((low | mid << 8 | high << 16).astype(np.float64)))
        ti = self.deviation(v - self.before if n else np.zeros_like(v))
        self.before = v
        for k, one in enumerate((si, ti)):
            self.sum[k] += one
            self.most[k] = max(self.most[k], one)
            self.least[k] = one if not n else min(self.least[k], one)

    def summary(self):
        text = f"SITI Summary:\nTotal frames: {self.n}\n"
        for k, name in enumerate(("Spatial", "Temporal")):
            text += "\n%s Information:\nAverage: %f\nMax: %f\nMin: %f\n" % (name, self.sum[k] / np.float32(self.n), self.most[k], self.least[k])
        self.say(text.rstrip("\n"))


def _mean(text, total, n):
    """%.7f of a mean; a NaN is the one of 0/0 in C, whose sign bit is set."""
    v = total / n
    return f"{text} mean: " + ("-nan" if math.isnan(v) else "%.7f" % v)


def _widths(src, at_y, at_x, way, radius):
    """vf_blurdetect.c's edge_width of each of these pixels."""
    h, w = src.shape
    dx = np.array([1, 1, 1, 0])[way]  # 45 up, 45 down, horizontal, vertical
    dy = np.array([-1, 1, 0, 1])[way]
    by = at_y - dy, at_x - dx
    inside = (by[0] >= 0) & (by[0] < h) & (by[1] >= 0) & (by[1] < w)
    sign = np.where(src[at_y, at_x] > np.where(inside, src[by[0].clip(0, h - 1), by[1].clip(0, w - 1)], 0), 1, -1)
    width, gone = np.zeros(len(at_y), np.int64), np.zeros(len(at_y), bool)
    for side, first in ((-1, 0), (1, 0)):
        going, found = np.ones(len(at_y), bool), np.full(len(at_y), radius)
        for k in range(radius):
            y1, x1 = at_y + side * k * dy, at_x + side * k * dx
            y2, x2 = y1 + side * dy, x1 + side * dx
            out = going & ((x2 < 0) | (x2 >= w) | (y2 < 0) | (y2 >= h))
            gone |= out
            going &= ~out
            if not going.any():
                break
            step = (src[y1.clip(0, h - 1), x1.clip(0, w - 1)] - src[y2.clip(0, h - 1), x2.clip(0, w - 1)]) * sign
            stop = going & ((step <= 0) if side < 0 else (step >= 0))
            found[stop] = k
            going &= ~stop
        width += found
    out = width.astype(np.float32)
    out = np.where(way < 2, (out.astype(np.float64) * 0.7).astype(np.float32), out)
    out[gone] = 0
    return out


class _Blurdetect(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.total = 0.0

    def take(self, got, n):
        h, w = self.info["size"]
        soft, edges, way = (_plane(v, (h, w)) for v in got)
        soft = soft.astype(np.int32)
        bw, bh = self.info["bw"], self.info["bh"]
        at_y, at_x = np.nonzero(edges[:h // bh * bh, :w // bw * bw])
        widths = _widths(soft, at_y, at_x, way[at_y, at_x], self.info["radius"])
        keep = widths.astype(np.float64) > 0.001
        block = (at_y // bh * (w // bw) + at_x // bw)[keep]
        widths = widths[keep].astype(np.float64)
        order = np.argsort(block, kind="stable")  # in the raster order of each block
        block, widths = block[order], widths[order]
        blocks = []
        for one in np.split(widths, np.flatnonzero(np.diff(block)) + 1):
            if len(one):
                sum_ = np.cumsum(one)[-1]
                if sum_ >= 2:
                    blocks.append(np.float32(sum_ / len(one)))
        blocks = np.sort(np.array(blocks, np.float32))
        count = math.ceil(np.float32(len(blocks)) * np.float32(self.info["pct"] / 100.0))
        blur = _running(blocks[:count])[-1] / np.float32(count) if count else np.float32("nan")
        self.total += float(blur)

    def summary(self):
        self.say(_mean("blur", self.total, self.n))


class _Blockdetect(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.total = 0.0
        self.grad = np.zeros(info["size"], np.float32)  # one buffer for all planes of all frames, whose sums go on

    def periods(self, at, sums, ret):
        """The loop over the periods: `sums(i)` of the line i of those at `at`, and of its two neighbours."""
        for period in range(self.info["least"], self.info["most"] + 1):
            on = at % period == period - 1
            if on.any() and not on.all():
                block = _running(np.maximum(np.maximum(sums(at[on]), sums(at[on] + 1)), sums(at[on] - 1)))[-1]
                rest = _running(sums(at[~on]))[-1]
                temp = (block / np.float32(on.sum())) / (rest / np.float32((~on).sum()))
                ret = ret if ret > temp else temp
        return ret

    @staticmethod
    def measure(v, axis):
        """Of each place along `axis` that has 3 before and 4 behind it: the step to the next over the steps around."""
        d = np.abs(np.diff(v, axis=axis))
        n = v.shape[axis]
        take = lambda k: d[:, 3 + k:n - 4 + k] if axis else d[3 + k:n - 4 + k]
        around = sum(take(k) for k in (1, 2, 3, -1, -2, -3))
        return take(0).astype(np.float32) / np.maximum(around, 1).astype(np.float32)

    def plane(self, src):
        h, w = src.shape
        g, ret = self.grad, np.float32(0)
        if w > 7 and h > 1:
            got = self.measure(src[1:], 1)
            g[:h * w].reshape(h, w)[1:, 3:w - 4] = got
            g[3:w - 4] = _running(got, g[3:w - 4][None], axis=0)[-1]
            ret = self.periods(np.arange(3, w - 4), lambda i: g[i], ret)
        if h > 7 and w > 1:
            got = self.measure(src[:, 1:], 0)
            rows = np.arange(3, h - 4)
            g[:h * w].reshape(h, w)[3:h - 4, 1:] = got
            g[rows * w] = _running(got, g[rows * w][:, None], axis=1)[:, -1]
            ret = self.periods(rows, lambda j: g[j * w], ret)
        return ret

    def take(self, got, n):
        block = np.float32(0)
        with np.errstate(all="ignore"):
            for v, s in zip(got, self.info["planes"]):
                block += self.plane(_plane(v, s).astype(np.int32))
            block /= np.float32(len(got))
        self.total += float(block)

    def summary(self):
        self.say(_mean("block", self.total, self.n))


class _Blackframe(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.types, self.key = None, 0

    def take(self, got, n):
        if not self.types or n >= len(self.types):
            raise ValueError("blackframe: the types of the pictures are not known")
        kind, key = self.types[n]
        if key:
            self.key = n
        part = int(_int32(got[0]).sum()) * 100 // (self.info["w"] * self.info["h"])
        if part >= self.info["amount"]:
            num, den = self.info["tb"]
            self.say("frame:%u pblack:%u pts:%d t:%f type:%c last_keyframe:%d" % (n, part, self.pts(n), self.pts(n) * (num / den), kind, self.key))


class _Corr(_Report):
    def __init__(self, info):
        super().__init__(info)
        k = len(info["planes"])
        self.total, self.each, self.least, self.most = 0.0, [0.0] * k, math.inf, -math.inf

    def take(self, got, n):
        sizes, k = self.info["planes"], len(self.info["planes"])
        f, score, scale = np.float32, 0.0, np.float32(1) / np.float32(255)
        for c in range(k):
            a, b = (_plane(got[i], sizes[c]) for i in (c, k + c))
            means = [f(np.float64(scale) * (int(v.sum(dtype=np.int64)) / float(v.size))) for v in (a, b)]
            x, y = (scale * v.astype(f).ravel() - m for v, m in zip((a, b), means))
            both, xx, yy = (_running(v)[-1] for v in (x * y, x * x, y * y))
            q = np.sqrt(xx * yy)
            one = float(min(max(both / q, f(-1)), f(1))) if q > 0 else float(xx == yy)
            score += one
            self.each[c] += one
        score /= k
        self.total += score
        self.least, self.most = min(self.least, score), max(self.most, score)

    def summary(self):
        each = "".join(" %c:%f" % (c, self.each[p] / self.n) for c, p in zip(self.info["letters"], self.info["order"]))
        self.say("corr%s average:%f min:%f max:%f" % (each, self.total / self.n, self.least, self.most))


# vf_vif.c's four filters
_VIF = [np.array(v.split(), np.float64).astype(np.float32) for v in (
    "0.00745626912 0.0142655009 0.0250313189 0.0402820669 0.0594526194 0.0804751068 0.0999041125 0.113746084 0.118773937 "
    "0.113746084 0.0999041125 0.0804751068 0.0594526194 0.0402820669 0.0250313189 0.0142655009 0.00745626912",
    "0.0189780835 0.0558981746 0.120920904 0.192116052 0.224173605 0.192116052 0.120920904 0.0558981746 0.0189780835",
    "0.054488685 0.244201347 0.402619958 0.244201347 0.054488685",
    "0.166378498 0.667243004 0.166378498")]
# glibc's log2f (e_log2f.c, its table and polynomial): numpy's own log2 is not the same to the last bit
_INVC = np.array([float.fromhex(v) for v in (
    "0x1.661ec79f8f3bep+0 0x1.571ed4aaf883dp+0 0x1.49539f0f010bp+0 0x1.3c995b0b80385p+0 0x1.30d190c8864a5p+0 0x1.25e227b0b8eap+0 "
    "0x1.1bb4a4a1a343fp+0 0x1.12358f08ae5bap+0 0x1.0953f419900a7p+0 0x1p+0 0x1.e608cfd9a47acp-1 0x1.ca4b31f026aap-1 "
    "0x1.b2036576afce6p-1 0x1.9c2d163a1aa2dp-1 0x1.886e6037841edp-1 0x1.767dcf5534862p-1").split()])
_LOGC = np.array([float.fromhex(v) for v in (
    "-0x1.efec65b963019p-2 -0x1.b0b6832d4fca4p-2 -0x1.7418b0a1fb77bp-2 -0x1.39de91a6dcf7bp-2 -0x1.01d9bf3f2b631p-2 "
    "-0x1.97c1d1b3b7afp-3 -0x1.2f9e393af3c9fp-3 -0x1.960cbbf788d5cp-4 -0x1.a6f9db6475fcep-5 0x0p+0 0x1.338ca9f24f53dp-4 "
    "0x1.476a9543891bap-3 0x1.e840b4ac4e4d2p-3 0x1.40645f0c6651cp-2 0x1.88e9c2c1b9ff8p-2 0x1.ce0a44eb17bccp-2").split()])
_POLY = [float.fromhex(v) for v in "-0x1.712b6f70a7e4dp-2 0x1.ecabf496832ep-2 -0x1.715479ffae3dep-1 0x1.715475f35c8b8p0".split()]


def _log2f(x):
    """Of float32 numbers that are normal and above 0."""
    ix = x.view(np.uint32).astype(np.int64)
    tmp = ix - 0x3f330000
    i = (tmp >> 19) & 15
    r = (ix - (tmp & ~0x7fffff)).astype(np.uint32).view(np.float32).astype(np.float64) * _INVC[i] - 1
    r2 = r * r
    y = _POLY[0] * r2 + (_POLY[1] * r + _POLY[2])
    y = y * r2 + (_POLY[3] * r + (_LOGC[i] + (tmp >> 23)))
    return np.where(ix == 0x3f800000, 0.0, y).astype(np.float32)


def _blurred(x, taps):
    """vif_filter1d: along the columns, then along the rows, each sum from the first tap on."""
    for axis in (0, 1):
        n, half = x.shape[axis], len(taps) // 2
        at = np.abs(np.arange(-half, n + half))
        at = np.where(at >= n, 2 * n - at - 1, at)
        total = np.zeros_like(x)
        for k, c in enumerate(taps):
            total += c * np.take(x, at[k:k + n], axis)
        x = total
    return x


def _vif_scores(ref, main):
    """compute_vif2 on two planes of float32."""
    f, scores = np.float32, []
    eps, two, one, zero = f(1e-10), f(2), f(1), f(0)
    for scale, taps in enumerate(_VIF):
        if scale:
            h, w = ref.shape
            ref, main = (_blurred(v, taps)[:h // 2 * 2:2, :w // 2 * 2:2] for v in (ref, main))
        mu1, mu2 = _blurred(ref, taps), _blurred(main, taps)
        s1 = np.maximum(_blurred(ref * ref, taps) - mu1 * mu1, zero)
        s2 = np.maximum(_blurred(main * main, taps) - mu2 * mu2, zero)
        s12 = np.maximum(_blurred(ref * main, taps) - mu1 * mu2, zero)
        g = s12 / (s1 + eps)
        sv = s2 - g * s12
        flat = s1 < eps
        g, sv, s1 = np.where(flat, zero, g), np.where(flat, s2, sv), np.where(flat, zero, s1)
        still = s2 < eps
        g, sv = np.where(still, zero, g), np.where(still, zero, sv)
        sv, g = np.where(g < 0, s2, sv), np.where(g < 0, zero, g)
        sv, g = np.maximum(sv, eps), np.minimum(g, f(100))
        num = _log2f(one + g * g * s1 / (sv + two))
        den = _log2f(one + s1 / two)
        num, den = (np.add.accumulate(np.add.accumulate(v, axis=1, dtype=f)[:, -1], dtype=f)[-1] for v in (num, den))
        scores.append(float(one if den <= np.finfo(f).eps else num / den))
    return scores


class _Vif(_Report):
    def __init__(self, info):
        super().__init__(info)
        self.total, self.least, self.most = [0.0] * 4, [math.inf] * 4, [-math.inf] * 4

    def take(self, got, n):
        size = self.info["planes"][0]
        main, ref = (_plane(got[i], size).astype(np.float32) - np.float32(128) for i in (0, 1))
        for i, score in enumerate(_vif_scores(ref, main)):
            self.total[i] += score
            self.least[i], self.most[i] = min(self.least[i], score), max(self.most[i], score)

    def summary(self):
        for i in range(4):
            self.say("VIF scale=%d average:%f min:%f: max:%f" % (i, self.total[i] / self.n, self.least[i], self.most[i]))


_REPORTS = {"psnr": _Psnr, "identity": _Identity, "msad": _Identity, "ssim": _Ssim, "blackdetect": _Blackdetect, "bbox": _Bbox,
            "cropdetect": _Cropdetect, "scdet": _Scdet, "freezedetect": _Freezedetect, "vmafmotion": _Vmafmotion,
            "corr": _Corr, "vif": _Vif, "idet": _Idet, "siti": _Siti, "blurdetect": _Blurdetect, "blockdetect": _Blockdetect, "blackframe": _Blackframe}


class Reports:
    """Those of a model: after each frame, `frame` with the values of its states; after the last one, `end`."""

    def __init__(self, model):
        entries = json.loads(next((p.value for p in model.metadata_props if p.key == "report"), "[]"))
        self.all = []  # (Report, [(first state, how many)])
        for e in entries:
            if e["kind"] == "more":
                self.all[-1][1].append((e["at"], e["n"]))
            else:
                self.all.append((_REPORTS[e["kind"]](e), [(e["at"], e["n"])]))

    def __bool__(self):
        return bool(self.all)

    def typed(self):
        """Those that print the types of the pictures: set their `types` to (letter, whether a key frame) of each frame."""
        return [r for r, _ in self.all if isinstance(r, _Blackframe)]

    def frame(self, states):
        for report, where in self.all:
            report.frame([v for at, n in where for v in states[at:at + n]])

    def end(self):
        return [line for report, _ in self.all for line in report.end()]
