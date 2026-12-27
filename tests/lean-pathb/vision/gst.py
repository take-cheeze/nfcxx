#!/usr/bin/env python3
"""The GStreamer element of tools/vision-gst: what a pipeline makes of frames against the same filters in ONNX Runtime.

VISION_GST=DIR has the plugin (tools/vision-gst/build.sh). Exit 77 without GStreamer. The frames have GStreamer's own layout,
with rows that are filled up to 4 bytes, so sizes that are no multiple of 4 test the copies.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import onnxruntime as ort

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../scripts"))
import vision_ffmpeg  # noqa: E402
import vision_host  # noqa: E402

GST = {"gray": "gray8", "gbrp": "gbr", "yuv420p": "i420", "yuv422p": "y42b", "yuv444p": "y444", "rgb24": "rgb", "bgr24": "bgr",
       "rgba": "rgba", "bgra": "bgra", "argb": "argb", "abgr": "abgr", "bgr0": "bgrx", "gbrap": "gbra", "yuva420p": "a420"}
CASES = [("yuv420p", 64, 48, "boxblur=2,hue=s=1.4"), ("yuv420p", 53, 37, "removegrain=2,scale=31:45"), ("yuv422p", 61, 30, "unsharp"), ("yuv444p", 33, 20, "format=gbrp"),
         ("gray", 49, 31, "sobel"), ("gbrp", 35, 22, "colorbalance=rs=.3:bh=-.2,rgbashift=3:1"), ("rgb24", 45, 20, "huesaturation=40"), ("bgr24", 46, 33, "scale=flags=accurate_rnd,format=yuv420p"),
         ("yuv420p", 66, 50, "format=rgb24,colortemperature=4000"), ("yuv420p", 64, 48, "split[a][b];[b]hflip[c];[a][c]hstack"), ("yuv444p", 34, 22, "format=gray"),
         ("rgba", 47, 31, "colorkey=red:.4:.2"), ("bgr0", 40, 30, "xbr=2"), ("yuv420p", 64, 48, "format=rgba"), ("yuva420p", 52, 38, "lumakey=.4:.2:.1"), ("gbrap", 45, 32, "alphaextract"),
         ("yuv420p", 320, 240, "transpose=1,cas=0.5")]
FRAMES = 5
fail = 0


def expect(name, ok, why=""):
    global fail
    if not ok:
        fail += 1
        print(f"FAIL {name}  {why}")


def layout(fmt, w, h):
    """(rows, bytes of a row, bytes with the filling) of each plane of a frame as GStreamer lays it out, and how many rows it takes"""
    f = vision_ffmpeg.Frame(fmt, w, h)
    if fmt in vision_ffmpeg.PACKED:
        n = len(f.sub)
        return [(h, n * w, n * w + 3 & -4, h)]
    out = []
    for p, (sw, sh) in enumerate(f.sub):
        rows, cols = f.size(p)
        width, height = (w + 1 & -2 if sw else w) >> sw, (h + 1 & -2 if sh else h) >> sh
        out.append((rows, cols, width + 3 & -4, height if sh or not any(s[1] for s in f.sub) else h + 1 & -2))
    return out


def pack(fmt, w, h, planes):
    data = b""
    for x, (rows, cols, stride, height) in zip(planes, layout(fmt, w, h)):
        full = np.full((height, stride), 0xAA, np.uint8)
        full[:rows, :cols] = x.reshape(rows, cols)
        data += full.tobytes()
    return data


def unpack(fmt, w, h, data, frames):
    parts = layout(fmt, w, h)
    size = sum(stride * height for *_, stride, height in parts)
    if len(data) != size * frames:
        raise ValueError(f"{len(data)} bytes against {frames} frames of {size}")
    out = []
    for i in range(frames):
        at, planes = i * size, []
        for rows, cols, stride, height in parts:
            planes.append(np.frombuffer(data, np.uint8, stride * height, at).reshape(height, stride)[:rows, :cols])
            at += stride * height
        out.append(planes)
    return out


def launch(plugin, *args):
    env = os.environ | {"GST_PLUGIN_PATH": plugin, "GST_REGISTRY": os.path.join(plugin, "registry.bin")}
    return subprocess.run(["gst-launch-1.0", *args], capture_output=True, text=True, env=env, timeout=100)


def main():
    if not shutil.which("gst-launch-1.0"):
        print("skipped: gst (needs gst-launch-1.0)")
        return 77
    with tempfile.TemporaryDirectory() as d:
        plugin = os.environ.get("VISION_GST")
        if not plugin:
            print("skipped: gst (needs VISION_GST, the directory of tools/vision-gst's element)")
            return 77

        def model(fmt, w, h, graph, name):
            m = vision_ffmpeg.to_model(["ffmpeg", "-f", "rawvideo", "-pix_fmt", fmt, "-s", f"{w}x{h}", "-i", "-", "-filter_complex", graph, "-f", "rawvideo", "-"])
            so = os.path.join(d, name + ".so")
            vision_host.build(vision_host.render(m), so, ["-O1", "-fopenmp"])
            return m, so

        def run(i):
            fmt, w, h, graph = CASES[i]
            m, so = model(fmt, w, h, graph, f"k{i}")
            rng = np.random.default_rng(i)
            frames = [[rng.integers(0, 256, s, dtype=np.uint8) for s in vision_ffmpeg.Frame(fmt, w, h).shape()] for _ in range(FRAMES)]
            a, b = (os.path.join(d, f"{n}{i}") for n in "ab")
            with open(a, "wb") as f:
                f.write(b"".join(pack(fmt, w, h, x) for x in frames))
            got = launch(plugin, "-v", "filesrc", "location=" + a, "!", "rawvideoparse", f"format={GST[fmt]}", f"width={w}", f"height={h}", "framerate=30000/1001", "!",
                         "visionfilter", "location=" + so, f"threads={1 + i % 3}", "!", "identity", "silent=false", "!", "filesink", "location=" + b)
            if got.returncode:
                return got.stderr
            ofmt, size = next(p.value for p in m.metadata_props if p.key == "video").split()[2:4]
            ow, oh = map(int, size.split("x"))
            session = ort.InferenceSession(m.SerializeToString(), providers=["CPUExecutionProvider"])
            images = [i.name for i in session.get_inputs()]
            if not re.search(r"visionfilter0.GstPad:src: caps = .*framerate=\(fraction\)30000/1001", got.stdout):
                return "the frame rate is lost"
            if [int(float(t) * 30000 / 1001 + .5) for t in re.findall(r"pts: \d+:\d+:(\d+\.\d+)", got.stdout)] != list(range(FRAMES)):
                return "the time stamps are lost"
            with open(b, "rb") as f:
                made = unpack(ofmt, ow, oh, f.read(), FRAMES)
            for x, y in zip(frames, made):
                x = [p[None] if fmt in vision_ffmpeg.PACKED else p[None, None] for p in x]
                want = session.run(None, dict(zip(images, x)))
                if not all(np.array_equal(p.ravel(), q.ravel()) for p, q in zip(want, y)):
                    return "other pixels"
            return ""
        with ThreadPoolExecutor(os.cpu_count()) as pool:
            for c, why in zip(CASES, pool.map(run, range(len(CASES)))):
                expect("{} {}x{} {}".format(*c), not why, why)

        # colours: what is said of them stays between Y'CbCr formats, and is what the filters make of them otherwise
        source = ["videotestsrc", "num-buffers=2", "!"]
        for graph, caps, want in (
                ("negate", "colorimetry=bt709", "bt709"), ("setparams=range=pc:colorspace=bt709", "colorimetry=bt601", "1:3:16:4"),
                ("format=gbrp", "colorimetry=bt601", None)):
            _, so = model("yuv420p", 64, 48, graph, "c")
            got = launch(plugin, "-v", *source, "video/x-raw,format=I420,width=64,height=48," + caps, "!", "visionfilter", "location=" + so, "!", "fakesink")
            line = re.search(r"visionfilter0.GstPad:src: caps = (.*)", got.stdout)
            has = line and re.search(r"colorimetry=\(string\)([\w:]+)", line[1])
            has = has[1] if has else None
            expect(f"the colours after {graph}", line and (has in (None, "sRGB", "1:1:5:1") if want is None else has == want), f"{has} {got.stderr}")
        # what does not fit is refused, and nothing crashes. A source that can make any size makes the kernel's
        _, so = model("yuv420p", 64, 48, "negate", "r")
        other = os.path.join(d, "other.so")
        subprocess.run(["cc", "-shared", "-x", "c", "-", "-o", other], input="int x;", text=True, check=True)
        _, over_time = model("yuv420p", 64, 48, "yadif", "t")
        for name, args, why in (
                ("a filter over time", [*source, "visionfilter", "location=" + over_time, "!", "fakesink"], "over time"),
                ("any size", [*source, "visionfilter", "location=" + so, "!", "fakesink"], None),
                ("another size", [*source, "video/x-raw,format=I420,width=66,height=48", "!", "visionfilter", "location=" + so, "!", "fakesink"], "could not link|negotiat"),
                ("another format", [*source, "video/x-raw,format=RGB,width=64,height=48", "!", "visionfilter", "location=" + so, "!", "fakesink"], "could not link|negotiat"),
                ("no location", [*source, "visionfilter", "!", "fakesink"], "location is not set"), ("no file", [*source, "visionfilter", "location=/nowhere.so", "!", "fakesink"], "nowhere"),
                ("another library", [*source, "visionfilter", "location=" + other, "!", "fakesink"], "was not made by")):
            got = launch(plugin, *args)
            expect(name, got.returncode == 0 if why is None else got.returncode > 0 and re.search(why, got.stderr), f"{got.returncode} {got.stderr}")
    print(f"{'ok' if not fail else 'FAIL'}: {len(CASES)} pipelines of the GStreamer element, its colours and what it refuses")
    return bool(fail)


if __name__ == "__main__":
    sys.exit(main())
