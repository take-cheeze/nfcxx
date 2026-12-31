#!/usr/bin/env python3
"""Runs an ffmpeg command with its filters as a compiled ONNX model: ffmpeg decodes and encodes, the model is in the middle.

    vision_run.py [--ffmpeg FFMPEG] [--threads N] [--save MODEL.onnx] [--dry-run] [-v]
                  'ffmpeg -i in.mp4 -vf "unsharp,scale=1280:720" -c:v libx264 -crf 20 out.mp4'

    ffmpeg -i in.mp4 -> raw frames -> the model of -vf (scripts/vision_ffmpeg.py, scripts/vision_host.py) -> raw frames
                     -> ffmpeg -i pipe -i in.mp4 -c:v libx264 ... out.mp4, with sound, subtitles and metadata of in.mp4

Several inputs (-i) may be given. Filters of two videos get one decoder for each, and the frames go together as ffmpeg's
framesync puts them (or as xfade, concat and freezeframes do); all must be at equal times of one rate, or one frame.

The output has the pixels, times and marks that the command itself makes. For that the decoder's and the encoder's formats are read
from two runs of ffmpeg on one frame. What would come out otherwise is refused: options that vision_ffmpeg.py does not know,
seeking, -map, -r, and a video whose frames are not one after the other at equal times. Filters over time (yadif, tmix, tile) get
the frames around each one, and may make more or fewer frames than there are.
"""
import argparse
import fcntl
import fractions
import functools
import os
import queue
import re
import shlex
import subprocess
import sys
import tempfile
import threading
import time

import numpy as np

import vision_ffmpeg
import vision_ffmpeg_filters
import vision_ffmpeg_measure
import vision_ffmpeg_text
import vision_filters_content
import vision_host

# Known to vision_ffmpeg, but they change times or streams in a way that a pipe does not carry
REFUSED = "ss to r map loop stream_loop fps_mode vsync noautorotate re".split()
FILTERS = "vf filter:v filter:v:0 filter_complex lavfi s video_size s:v pix_fmt pixel_format sws_flags".split()
MATRIX = {"bt709": "bt709", "smpte170m": "bt601", "bt470bg": "bt601", "fcc": "fcc", "smpte240m": "smpte240m", "bt2020nc": "bt2020", "bt2020c": "bt2020"}


PADDED = ("bgr0", "rgb0", "0rgb", "0bgr")


def split(command):
    """(program, [(options before an -i, input)], options behind the last one, output)"""
    args = shlex.split(command) if isinstance(command, str) else list(command)
    program = args.pop(0) if args and re.search(r"(^|/)ffmpeg[^/]*$", args[0]) else "ffmpeg"
    inputs, now, out = [], [], None
    last = max((i for i, a in enumerate(args) if a == "-i"), default=0)
    i = 0
    while i < len(args):
        a = args[i]
        name = a[1:] if a.startswith("-") and a != "-" else None
        if name is None:
            out = a
            i += 1
            continue
        if name in REFUSED:
            raise ValueError(f"{a}: the times or the streams of the output would not be those of the input")
        if name == "i":
            inputs.append((now, args[i + 1]))
            now = []
        else:
            now += args[i:i + 1 + (name not in vision_ffmpeg.SWITCHES)]
        i += 1 + (name not in vision_ffmpeg.SWITCHES)
    assert not inputs or i > last
    return program, inputs, now, out


class Video:
    """What ffmpeg prints of a stream of video."""

    def __init__(self, line):
        m = re.search(r"Video: \S+.*?, (\w+)(?:\(((?:[^()]|\([^)]*\))*)\))?, (\d+)x(\d+)(?: \[SAR (\d+:\d+))?", line)
        if not m:
            raise ValueError(f"the line '{line.strip()}' is not understood")
        self.fmt, self.w, self.h, self.sar = m[1], int(m[3]), int(m[4]), m[5]
        self.range = self.field = None
        self.colour = [None] * 3  # matrix, primaries, transfer
        for word in (m[2] or "").split(", "):
            if word in ("tv", "pc"):
                self.range = word
            elif word in ("top first", "bottom first", "top coded first (swapped)", "bottom coded first (swapped)"):
                self.field = "tff" if word.startswith("top") else "bff"
            elif word and word != "progressive":
                parts = word.split("/")
                self.colour = [None if p == "unknown" else p for p in (parts if len(parts) == 3 else parts * 3)]
        self.full = {None: None, "pc": True, "tv": False}[self.range]
        self.default = "(default)" in line
        # yuvj420p is yuv420p of the full range; the packed ones with an unused byte are converted without loss by ffmpeg itself
        self.planar = "gbrp" if self.fmt in PADDED else self.fmt.replace("yuvj", "yuv")

    def marks(self):
        """The filters that mark frames like these."""
        p = [f"range={self.range}"] if self.range else []
        p += [f"{k}={v}" for k, v in zip(("colorspace", "color_primaries", "color_trc"), self.colour) if v]
        p += [f"field_mode={self.field or 'prog'}"]
        return ([f"setsar={self.sar.replace(':', '/')}:max={2 ** 31 - 1}"] if self.sar else []) + ["setparams=" + ":".join(p)]


def ask(cmd):
    """What ffmpeg says of one frame: (the streams that are taken from the input, the video of the output)."""
    got = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True)
    log = got.stderr.decode(errors="replace")
    if got.returncode or "Output #0" not in log:
        raise ValueError(f"{shlex.join(cmd)}:\n{log[-1500:]}")
    where = re.findall(r"^  Stream #(\d+):(\d+)(?:\[\w+\])?(?:\(\w+\))?(?: \([^)]*\))? -> (?:#0:(\d+))?", log, re.M)
    line = next((s for s in log[log.index("Output #0"):].splitlines() if "Video:" in s), None)
    if line is None:
        raise ValueError("the output has no video")
    return where, Video(line)


class Job:
    def __init__(self, command, ffmpeg=None):
        c = vision_ffmpeg.parse_command(command)
        program, inputs, after, self.out = split(command)
        self.ffmpeg = ffmpeg or program
        quiet = ("v", "loglevel")
        mine = ("y", "n", "hide_banner", "nostdin", "stats", "nostats")
        self.flags = [f for f in ("-y", "-n") if f in [a for o, _ in inputs for a in o] + after]
        inputs = [(_without(o, (*quiet, *mine)), source) for o, source in inputs]
        self.input = [a for o, source in inputs for a in (*o, "-i", source)]
        self.options = _without(after, (*quiet, *mine, *FILTERS))
        run = [self.ffmpeg, "-hide_banner", "-nostdin", "-v", "info"]
        with tempfile.TemporaryDirectory() as d:
            name = os.path.join(d, os.path.basename(self.out) if self.out != "-" else "out")
            keep = _without(after, (*quiet, "y", "n"))
            if "%" in name or re.match(r"\w+:", self.out):
                raise ValueError(f"the output {self.out}: only a file, or -")
            where, self.want = ask([*run, "-y", *self.input, *keep, "-frames:v", "1", name])
        # (input, stream) of each stream that is read; `to`: its stream of the output, "" if it goes into the filters
        where = [(int(k), int(s), to) for k, s, to in where]
        steps = vision_ffmpeg_text.link(c["graph"], vision_ffmpeg_filters.pads)[0] if c["graph"] else []
        pads = sorted({int(str(i or "#0")[1:]) for st in steps for i in st[2] if i is None or str(i).startswith("#")})
        if steps and not pads:
            raise ValueError("the filters read no video: give a source as an input, with -f lavfi -i")
        if len(pads) < 2:  # the video that ffmpeg takes by itself, which may be of any input
            video = next(((k, s) for k, s, to in where if to in ("", "0")), None)
            if video is None:
                raise ValueError("the video is not the first stream of the output")
            videos = [video]
        else:
            videos = [next(((k, s) for k, s, to in where if k == pad and to == ""), None) for pad in range(max(pads) + 1)]
            if None in videos or [k for k, _ in videos] != pads:
                raise ValueError("the filters read the videos of the inputs from the first one on, one of each")
        others = [(k, s) for k, s, _ in where if (k, s) not in videos]
        haves, timings = [], []
        for k, s in videos:
            pick = ["-map", f"{k}:{s}"]
            haves.append(ask([*run, *self.input, *pick, "-frames:v", "1", "-c:v", "rawvideo", "-f", "null", "-"])[1])
            timings.append(self._rate(pick, [*inputs[k][0], inputs[k][1]]))
        self.have, (self.rate, self.timing) = haves[0], timings[0]
        for rate, timing in timings[1:]:
            if timing and timing != self.timing:
                raise ValueError("the videos are not of one rate and time base")
        self.decodes = [[self.ffmpeg, "-v", "error", "-nostdin", *self.input, "-map", f"{k}:{s}", "-c:v", "rawvideo",
                         *(["-pix_fmt", h.planar] if h.fmt in PADDED else []), "-fps_mode", "passthrough", "-f", "rawvideo", "pipe:1"]
                        for (k, s), h in zip(videos, haves)]
        self.decode = self.decodes[0]
        self.shapes = [vision_ffmpeg.Frame(h.planar, h.w, h.h).shape() if h.planar in vision_ffmpeg.FORMATS else None for h in haves]
        have, want = self.have, self.want
        self.decode = [self.ffmpeg, "-v", "error", "-nostdin", *self.input, *pick, "-c:v", "rawvideo", *(["-pix_fmt", have.planar] if have.fmt in PADDED else []),
                       "-fps_mode", "passthrough", "-f", "rawvideo", "pipe:1"]
        after = c["after"] + ([("format", want.planar)] if want.fmt not in PADDED else [])
        for h in haves:
            if h.planar not in vision_ffmpeg.FORMATS or want.planar not in vision_ffmpeg.FORMATS:
                raise ValueError(f"from {h.fmt} to {want.fmt}: there are {', '.join(vision_ffmpeg.FORMATS)}")
        # Which of the frames are marked as interlaced, only the decoder knows
        like = vision_ffmpeg.probe(self.ffmpeg)
        make = functools.partial(vision_ffmpeg.filters, c["graph"], have.w, have.h, have.planar, like, after, c["flags"],
                                 full=have.full, matrix=MATRIX.get(have.colour[0]), field="?" if have.field else None, timing=self.timing,
                                 others=[{"w": h.w, "h": h.h, "fmt": h.planar, "full": h.full, "matrix": MATRIX.get(h.colour[0]),
                                          "field": "?" if h.field else None} for h in haves[1:]])
        frames = make()
        frame = frames[0] if isinstance(frames, list) else frames
        if isinstance(frames, list) and len({f.field for f in frames}) > 1:
            raise ValueError("frames that are not all marked with the same field order")
        if "yuvj" in have.fmt + want.fmt and (have.fmt[:4] != want.fmt[:4] or any(n.op_type == "scale" for n in frame.nodes)):
            raise ValueError(f"a conversion from {have.fmt} to {want.fmt}")
        names = [f[0] for chain in vision_ffmpeg_text.parse_graph(c["graph"]) for f in chain] + [n for n, _ in after]
        last = {n: i for i, n in enumerate(names)}
        if "delogo" in names and have.sar not in (None, "0:1", "1:1"):
            raise ValueError(f"delogo of pixels of the shape {have.sar}")
        if "interleave" in names:
            raise ValueError("interleave: its frames keep their times, two at one time")
        if "untile" in names:
            raise ValueError("untile: ffmpeg says of each of its frames that it is there as long as the whole one was")
        if any(h.fmt in PADDED for h in haves) and any(n.op_type == "scale" for n in frame.nodes):
            raise ValueError(f"a conversion from {have.fmt}")
        if want.fmt in PADDED and (frame.fmt not in vision_ffmpeg.RGB or last.get("scale", -1) > last.get("format", -1)):
            raise ValueError(f"a conversion to {want.fmt}: end the filters with format=gbrp")
        if (frame.w, frame.h) != (want.w, want.h):
            raise ValueError(f"the model's frames are {frame.w}x{frame.h}, those of ffmpeg {want.w}x{want.h}")
        self.model = vision_ffmpeg.frame_model(frames)
        self.edge = lambda edge: vision_ffmpeg.frame_model(make(edge=edge))  # the model for the first or the last frames
        self.window = w = vision_ffmpeg.window(self.model)
        cut = next((a for a in self.options if a in ("-t", "-to", "-frames", "-frames:v", "-vframes", "-fs")), None)
        if cut and vision_ffmpeg_measure.Reports(self.model):
            raise ValueError(f"{cut}: what a measuring filter prints is of the frames that ffmpeg gives it, which may be more than the output has")
        given = next((fractions.Fraction(int(v[5]), int(v[6])) for v in (op.split(":") for op in w["view"]) if v[0] == "fps"), fractions.Fraction(self.rate))
        cycle = next((int(v.split(":")[1]) for v in w["view"] if v.startswith("decimate:")), None)
        if cycle:
            given *= fractions.Fraction(cycle - 1, cycle)
        rate = given * len(w["after"]) / w["step"][0]
        trimmed, gaps = 0, False  # trim keeps the times of the frames, select leaves gaps between them; setpts undoes it
        for name, *args in (op.split(":") for op in w["view"]):
            if name == "trim":
                trimmed += int(args[0])
            elif name in ("select", "mpdecimate", "thumbnail"):
                gaps = True
            elif name == "setpts":
                trimmed, gaps = 0, gaps and args[0] != "count"
        still = self.out.lower().endswith((".png", ".ppm", ".bmp")) and any(a in ("-frames:v", "-vframes") and b == "1" for a, b in zip(self.options, self.options[1:]))
        if gaps and not (still and any(v.startswith("thumbnail:") for v in w["view"])):  # one picture has no times
            raise ValueError("select: its frames keep their times, which need not be equal ones (setpts=N/FRAME_RATE/TB)")
        start = (w["first"][0] + w["late"][0] + trimmed) / given
        if cycle and self._first_kept(w["view"]):
            start += 1 / given  # its times begin at the first frame that stays, rounded to one of its own
        pipe = ["-f", "rawvideo", "-pix_fmt", frame.fmt if want.fmt in PADDED else want.fmt, "-s", f"{want.w}x{want.h}", "-framerate", f"{rate.numerator}/{rate.denominator}", *(["-itsoffset", f"{float(start):.9f}"] if start else []), "-i", "pipe:0"]
        # The model's video is input 0 here, so the command's inputs are one further on. Chapters come from the first
        # input that has them, unless the command has one: then the pipe has none
        maps = ["-map", "0:v:0", *(a for k, s in others for a in ("-map", f"{k + 1}:{s}")), "-map_metadata", "1",
                *(["-map_chapters", "1"] if len(inputs) == 1 else []),
                *(["-map_metadata:s:0", f"{videos[0][0] + 1}:s:{videos[0][1]}"] if len(videos) == 1 else []),
                "-disposition:0", "default" if want.default else "0"]
        self.encode = [self.ffmpeg, "-v", "error", *self.flags, *pipe, *self.input, *maps, "-vf", ",".join(want.marks()), *self.options, self.out]

    def _first_kept(self, view):
        """The number of the first frame that decimate keeps, which is 0 or 1: what it decides about its first frames."""
        cycle = int(view[0].split(":")[1])
        shapes = vision_ffmpeg.Frame(self.have.planar, self.have.w, self.have.h).shape()
        got = subprocess.run([*self.decode[:-1], "-frames:v", str(cycle), "pipe:1"], capture_output=True)
        size = len(_frame(shapes)[0])
        if got.returncode or not got.stdout or len(got.stdout) % size:
            raise ValueError(f"the first frames: {got.stderr[-500:]}")
        frames = []
        for at in range(0, len(got.stdout), size):
            data, planes = _frame(shapes)
            data[:] = got.stdout[at:at + size]
            frames.append(planes)
        _, source = vision_ffmpeg.view_of(view[:1], lambda i: min(len(frames), i + 1), frames.__getitem__)
        return source(0)

    def _types(self):
        """(The type of the picture, whether it is a key frame) of each frame of the first video, which only the decoder knows."""
        at = self.decode.index("-c:v")
        got = subprocess.run([self.ffmpeg, "-v", "info", *self.decode[3:at], "-vf", "showinfo=checksum=0", "-fps_mode", "passthrough", "-f", "null", "-"],
                             capture_output=True, text=True)
        found = [(m[2], m[1] == "1") for m in re.finditer(r"\] n: *\d+ .*?iskey:(\d) type:(.)", got.stderr)]
        if got.returncode or not found:
            raise ValueError(f"the types of the pictures: {got.stderr[-500:]}")
        return found

    def _rate(self, pick, source):
        """(The frame rate as a fraction, (ticks of the time base per frame, ticks per second)), or ValueError if the frames do
        not have one."""
        endless = any(k in source for k in ("lavfi", "rawvideo"))
        got = subprocess.run([self.ffmpeg, "-v", "error", "-nostdin", *self.input, *pick, "-c", "copy", *(["-frames:v", "3"] if endless else []), "-f", "framecrc", "-"],
                             capture_output=True, text=True)
        base = re.search(r"^#tb 0: (\d+)/(\d+)", got.stdout, re.M)
        pts = sorted(int(s.split(",")[2]) for s in got.stdout.splitlines() if s and s[0] != "#")
        if got.returncode or not base or not pts:
            raise ValueError(f"the times of the frames: {got.stderr[-500:]}")
        step = pts[1] - pts[0] if len(pts) > 1 else 0
        if pts[0] != 0 or (len(pts) > 1 and (step < 1 or any(b - a != step for a, b in zip(pts, pts[1:])))):
            raise ValueError("the frames are not at equal times from 0 on")
        if not step:
            return "25", None
        return f"{base[2]}/{int(base[1]) * step}", (step, fractions.Fraction(int(base[2]), int(base[1])))

    def run(self, threads=None):
        """Decodes, filters and encodes at the same time -> (frames, seconds, seconds of all threads in the model).
        Each thread has a frame of its own: rows of one frame for each would wait for one another whenever ffmpeg has the cores."""
        threads = threads or os.cpu_count()
        kernels = {(): vision_host.load(self.model, 1)}
        kernels |= {(e,): vision_host.load(self.edge((e,)), 1) for e in self.window["edges"]}
        inputs, outputs, making = kernels[()].inputs, kernels[()].outputs, threading.Lock()
        dtype = kernels[()].dtype  # float frames (gbrpf32le) stay float32 all the way
        # what goes from each frame to the next one: the last inputs and outputs. The frames are then filtered one by one
        kept = self.window["state"][0]
        state = [[np.zeros(s, np.uint8) for s in inputs[len(inputs) - kept:]], [np.empty(s, np.uint8) for s in inputs[len(inputs) - kept:]]]
        outputs = outputs[:len(outputs) - kept]
        if kept:
            kernels = {k: v.twin(threads) for k, v in kernels.items()}  # the rows of one frame at the same time
            rows, threads = threads, 1
        size = len(_frame(outputs, dtype)[0]) // len(self.window["after"])  # of one result
        reports = vision_ffmpeg_measure.Reports(self.model)
        if typed := reports.typed():
            types = self._types()
            for r in typed:
                r.types = types
        sync = self.window["sync"]
        sources = vision_ffmpeg.drawn(self.model)  # the frames of sources that move, which are drawn one after the other
        planes_drawn = sum(i.name.startswith("d") for i in self.model.graph.input)
        counts = [len(s) for s in self.shapes] if sync else [(len(inputs) - kept - len(self.window["numbered"]) - planes_drawn) // len(self.window["frames"])]
        start, spent = time.time(), [0.0] * threads
        decs = [subprocess.Popen(d, stdout=subprocess.PIPE, bufsize=0) for d in self.decodes]
        enc = subprocess.Popen(self.encode, stdin=subprocess.PIPE, bufsize=0)
        for pipe in (*(d.stdout for d in decs), enc.stdin):
            _wide(pipe)
        ready, free, stop, errors = queue.Queue(), queue.Queue(), threading.Event(), []
        room = threading.Semaphore(threads + 1)  # for what is in `ready`: the decoder is not to run ahead
        done, news = {}, threading.Condition()  # number -> result, until it is its turn
        for _ in range(threads + 2):
            free.put(_frame(outputs, dtype))
        stores, at = [], 0
        for c in counts:
            stores.append(_Store(inputs[at:at + c], dtype))
            at += c
        store = _Stores(stores) if sync else stores[0]

        finished = [False] * len(decs)  # read to their ends

        def reader(k, store):
            n = 0  # frames that were read
            ended = False

            def have(i):
                nonlocal n, ended
                while n <= i and not ended:
                    f = store.new(n)
                    got = _fill(decs[k].stdout, f[0])
                    ended = got != len(f[0])
                    finished[k] = ended
                    if ended and got and not stop.is_set():
                        raise ValueError(f"the decoder's last frame has {got} of {len(f[0])} bytes")
                    n += not ended
                return min(n, i + 1)
            return have, lambda: n

        def read():
            readers = [reader(k, s) for k, s in enumerate(stores)]
            have, read_so_far = readers[0]
            groups = (vision_ffmpeg.synced(self.model, [h for h, _ in readers]) if sync else
                      vision_ffmpeg.groups(self.model, have, store.planes, store.release))
            m = 0
            try:
                for numbers, count, edges in groups:
                    room.acquire()
                    if stop.is_set():
                        break
                    extra = [p for s in sources for p in next(s)]  # result m is of frame m: no filter over time goes with them
                    ready.put((m, (numbers, store.use(numbers), [*extra, *numbers.counted], count, tuple(edges))))
                    m += 1
                    if sync:  # each video only goes forward
                        for k, i in numbers:
                            stores[k].drop(i)
                        continue
                    w = self.window
                    needed = w["first"][0] + m * w["step"][0] + min(w["frames"])
                    # what keeps frames by their content is first, and its choices only go forward
                    by_content = any(v.split(":")[0] in vision_filters_content.NAMES for v in w["view"])
                    store.drop(min(min(numbers) if by_content else vision_ffmpeg.keeps(w["view"], max(0, needed)), read_so_far() - w["end"][0]))
            finally:
                for _ in range(threads):
                    ready.put((m, None))

        def work(i):
            own = dict(kernels) if kept else {k: v.twin() for k, v in kernels.items()}
            while not stop.is_set():
                g = free.get()  # first: so the frame whose turn it is always has memory for its result
                n, group = ready.get()
                if group is not None:
                    room.release()
                    numbers, planes, counted, count, edges = group
                    if edges not in own:  # of a video so short that its first frame is its last one
                        with making:
                            own[edges] = vision_host.load(self.edge(edges), rows if kept else 1)
                    t = time.time()
                    own[edges](*(p for f in planes for p in f), *counted, *state[0], out=[*g[1], *state[1]] if kept else g[1])
                    state.reverse()
                    reports.frame(state[0])  # there are states, so the frames come one after the other
                    spent[i] += time.time() - t
                    store.done(numbers)
                with news:
                    done[n] = (g, count) if group is not None else None
                    news.notify()
                if group is None:
                    return

        def guard(f, *args):
            try:
                f(*args)
            except Exception as e:  # noqa: BLE001 - it is raised again below
                errors.append(e)
                stop.set()
                with news:
                    news.notify()
        workers = [threading.Thread(target=guard, args=(read,))] + [threading.Thread(target=guard, args=(work, i)) for i in range(threads)]
        for t in workers:
            t.start()
        turn = frames = 0
        try:
            while True:
                with news:
                    news.wait_for(lambda: turn in done or errors)
                    if errors:
                        break
                    got = done.pop(turn)
                if got is None:
                    break
                g, count = got
                _drain(enc.stdin, g[0][:count * size])
                turn += 1
                frames += count
                free.put(g)
        except BrokenPipeError:  # it has what it wants (-t, -frames:v), or it failed: its exit code says so
            stop.set()
        early = stop.is_set()
        if early:
            for d in decs:
                d.kill()
            room.release()
            for _ in range(threads):
                free.put(_frame(outputs, dtype))
        try:
            enc.stdin.close()
        except BrokenPipeError:
            pass
        for t in workers:
            t.join()
        for d, whole in zip(decs, finished):
            if sync and not whole:  # another video ended first
                d.kill()
            d.stdout.close()
        codes = [d.wait() for d in decs]
        code = enc.wait()
        if errors:
            raise errors[0]
        if code or not early and any(c and (whole or not sync) for c, whole in zip(codes, finished)):
            raise ValueError(f"ffmpeg failed: decoder {codes}, encoder {code}")
        self.said = reports.end()  # what ffmpeg prints of the measuring filters
        return frames, time.time() - start, sum(spent)


class _Store:
    """The frames of the video that are still needed, by their numbers. The memory of the others is used again."""

    def __init__(self, shapes, dtype=np.uint8):
        self.dtype = dtype
        self.shapes, self.frames, self.users, self.spare, self.kept, self.lock = shapes, {}, {}, [], 0, threading.Lock()

    def new(self, n):
        with self.lock:
            self.frames[n] = f = self.spare.pop() if self.spare else _frame(self.shapes, self.dtype)
            self.users[n] = 0
        return f

    def planes(self, n):
        return self.frames[n][1]

    def release(self, n):
        """Nothing will ask for this frame."""
        with self.lock:
            if n in self.frames and not self.users[n]:
                self.spare.append(self.frames.pop(n))

    def use(self, numbers):
        with self.lock:
            for n in numbers:
                self.users[n] += 1
            return [self.frames[n][1] for n in numbers]

    def done(self, numbers):
        with self.lock:
            for n in numbers:
                self.users[n] -= 1
            self._sweep()

    def drop(self, below):
        """The reader will not ask for frames before this one any more."""
        with self.lock:
            self.kept = below
            self._sweep()

    def _sweep(self):
        for n in [n for n in self.frames if n < self.kept and not self.users[n]]:
            self.spare.append(self.frames.pop(n))


class _Stores:
    """The frames of several videos: a _Store for each, and the numbers are (video, number)."""

    def __init__(self, stores):
        self.stores = stores

    def use(self, numbers):
        return [self.stores[k].use([i])[0] for k, i in numbers]

    def done(self, numbers):
        for k, i in numbers:
            self.stores[k].done([i])


def _without(args, names):
    """Options without those of these names, and their values."""
    out, i = [], 0
    while i < len(args):
        n = 1 + (args[i][1:] not in vision_ffmpeg.SWITCHES)
        if args[i][1:] not in names:
            out += args[i:i + n]
        i += n
    return out


def _frame(shapes, dtype=np.uint8):
    """(memory for a frame as rawvideo has it, its planes)"""
    size = np.dtype(dtype).itemsize
    data = np.zeros(sum(int(np.prod(s)) for s in shapes) * size, dtype=np.uint8)
    planes, at = [], 0
    for s in shapes:
        n = int(np.prod(s)) * size
        planes.append(data[at:at + n].view(dtype).reshape(s))
        at += n
    return memoryview(data), planes


def _wide(pipe):
    try:
        fcntl.fcntl(pipe, getattr(fcntl, "F_SETPIPE_SZ", 1031), 1 << 20)
    except OSError:
        pass  # only slower


def _fill(pipe, data):
    n = 0
    while n < len(data):
        got = pipe.readinto(data[n:])
        if not got:
            break
        n += got
    return n


def _drain(pipe, data):
    n = 0
    while n < len(data):
        n += pipe.write(data[n:])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ffmpeg", help="the program to run; default: the command's")
    ap.add_argument("--threads", type=int, help="frames that are filtered at the same time; default: the number of cores")
    ap.add_argument("--save", metavar="MODEL.onnx")
    ap.add_argument("--dry-run", action="store_true", help="only print the two commands")
    ap.add_argument("-v", action="store_true", help="print the frames per second")
    ap.add_argument("command", nargs="+", help="the command, as one argument or after --")
    a = ap.parse_args()
    try:
        job = Job(a.command[0] if len(a.command) == 1 else a.command, a.ffmpeg)
        if a.save:
            with open(a.save, "wb") as f:
                f.write(job.model.SerializeToString())
        if a.dry_run:
            decode = " |\n".join(shlex.join(d) for d in job.decodes)
            return print(f"{decode} |\n  the model |\n  {shlex.join(job.encode)}")
        frames, seconds, model = job.run(a.threads)
        for line in job.said:
            print(line, file=sys.stderr)
    except (ValueError, FileNotFoundError) as e:
        sys.exit("vision_run: %s" % e)
    if a.v:
        print(f"{frames} frames in {seconds:.2f} s ({frames / seconds:.1f} per second), {model:.2f} s of all threads in the model", file=sys.stderr)


if __name__ == "__main__":
    main()
