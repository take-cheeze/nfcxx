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
PAIRS = ("psnr", "identity", "msad", "ssim", "more")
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


_REPORTS = {"psnr": _Psnr, "identity": _Identity, "msad": _Identity, "ssim": _Ssim, "blackdetect": _Blackdetect, "bbox": _Bbox,
            "cropdetect": _Cropdetect, "scdet": _Scdet, "freezedetect": _Freezedetect, "vmafmotion": _Vmafmotion}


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

    def frame(self, states):
        for report, where in self.all:
            report.frame([v for at, n in where for v in states[at:at + n]])

    def end(self):
        return [line for report, _ in self.all for line in report.end()]
