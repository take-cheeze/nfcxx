#!/usr/bin/env python3
"""The Ruby runner (scripts/uopgen/vision/run.rb) and its libraries against the Python ones and ffmpeg.

For every command of video.py: ffmpeg's frames, the output file of scripts/vision_run.py and that of run.rb must agree, the two
runners' files byte for byte. A filter that is not in the Ruby port is skipped. The models of --custom, --lower, --define and of
the OpenCV functions (cv.rb) must be Python's bytes. FFMPEG=PATH as for video.py; VISION_ONNX=PATH for the compiler.
"""
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import onnx

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "../../.."))
sys.path[:0] = [HERE, os.path.join(ROOT, "scripts")]

import video  # noqa: E402
import vision_cv  # noqa: E402
import vision_ffmpeg  # noqa: E402
import vision_onnx  # noqa: E402
import vision_run  # noqa: E402

RUBY = os.path.join(ROOT, "scripts/uopgen/vision")


def ruby(script, *args):
    return subprocess.run(["ruby", "-W0", os.path.join(RUBY, script), *args], capture_output=True, text=True)


def command(text, name):
    return [video.FFMPEG, *text.replace("OUT", name).split()]


def read(path):
    with open(path, "rb") as f:
        return f.read()


def stable(path):
    """The file's bytes; a Matroska file has a random number in it, so it is muxed anew without one."""
    if path.endswith(".mkv"):
        video.ff("-v", "error", "-i", path, "-map", "0", "-c", "copy", "-fflags", "+bitexact", "-y", "exact_" + path)
        path = "exact_" + path
    return read(path)


def files(case):
    i, text = case
    r = ruby("run.rb", "--threads", "2", "--", *command(text, f"rb{i}"))
    if r.returncode and "is not supported (there are" in r.stderr:
        return text, None
    try:
        video.ff("-v", "error", *command(text, f"want{i}")[1:])
        vision_run.Job(command(text, f"py{i}")).run(2)
        if r.returncode:
            return text, r.stderr[-900:]
        out = text.split()[-1].replace("OUT", "")
        if stable(f"rb{i}{out}") != stable(f"py{i}{out}"):
            return text, "not the bytes of vision_run.py's file"
        return text, "" if video.seen(f"want{i}{out}") == video.seen(f"rb{i}{out}") else "not ffmpeg's frames"
    except ValueError as e:
        return text, str(e)


def said(text):
    r = ruby("run.rb", "--", video.FFMPEG, *text.split(), "-f", "null", "-")
    if r.returncode and "is not supported (there are" in r.stderr:
        return text, None
    job = vision_run.Job([video.FFMPEG, *text.split(), "-f", "null", "-"])
    job.run(2)
    return text, "" if not r.returncode and r.stderr == "".join(s + "\n" for s in job.said) else r.stderr[-900:]


def refused(text):
    args = text.split()
    if "OUT" not in text:
        args += ["-f", "null", "-"]
    r = ruby("run.rb", "--", video.FFMPEG, *args)
    return text, "" if r.returncode and r.stderr.startswith("vision_run:") else f"is accepted {r.stderr[-300:]}"


def models():
    """[name, what is wrong] of the models that must be the same bytes."""
    out = []

    def same(name, want, script, *args):
        path = f"m{len(out)}.onnx"
        r = ruby(script, "-o", path, *args)
        out.append((name, r.stderr[-900:] if r.returncode else "" if read(path) == want.SerializeToString() else "other bytes"))
        return path

    for fs in (["negate"], ["negate", "hflip", "vflip"], ["cv.gaussian 5", "threshold binary 100 255", "transpose"],
               ["crop 2 4 20 30", "border reflect101 1 2 3 4"]):
        name = " | ".join(fs)
        same(f"build {name}", vision_onnx.build([48, 64], fs), "define.rb", "48 64", *fs)
        model = vision_onnx.build_custom([48, 64], fs)
        onnx.save(model, "custom.onnx")
        same(f"--custom {name}", model, "define.rb", "--custom", "48 64", *fs)
        same(f"--lower {name}", vision_onnx.lower(onnx.load("custom.onnx")), "define.rb", "--lower", "custom.onnx")
        same(f"--define {name}", vision_onnx.define(onnx.load("custom.onnx")), "define.rb", "--define", "custom.onnx")
    cmd = "ffmpeg -s 64x48 -pix_fmt yuv420p -i a -vf yadif,scale=32:24 out"
    path = same("command --custom", vision_ffmpeg.to_model(cmd, custom=True), "cli.rb", "--custom", cmd)
    same("--lower of it", vision_onnx.lower(onnx.load(path)), "define.rb", "--lower", path)
    return out


# the same functions for both, in their own words
CV_SHAPES = {"motion": [(67, 53), (67, 53)], "outputs": [(67, 53)], "skin": [(66, 52, 3)], "small": [(66, 52, 3)], "cut": [(67, 53)]}


def cv_functions(cv):
    return {"motion": lambda a, b: cv.threshold(cv.absdiff(cv.GaussianBlur(a, (5, 5), 0), cv.blur(b, (3, 3))), 25, 255, cv.THRESH_BINARY)[1],
            "outputs": lambda a: (cv.erode(a, None), cv.add(a, 40)),
            "skin": lambda a: cv.morphologyEx(cv.inRange(cv.cvtColor(a, cv.COLOR_BGR2HSV), (0, 40, 60), (25, 180, 255)), cv.MORPH_OPEN, None),
            "small": lambda a: cv.resize(cv.cvtColor(a, cv.COLOR_BGR2GRAY), (24, 31)),
            "cut": lambda a: cv.copyMakeBorder(a[3:40, ::-1], 1, 2, 3, 4, cv.BORDER_REFLECT_101)}


CV_RUBY = r"""
require ARGV[0]
CV = UopGen::Vision::OpenCV
F = {
  "motion" => ->(a, b) { CV.threshold(CV.absdiff(CV.GaussianBlur(a, [5, 5], 0), CV.blur(b, [3, 3])), 25, 255, CV::THRESH_BINARY)[1] },
  "outputs" => ->(a) { [CV.erode(a, nil), CV.add(a, 40)] },
  "skin" => ->(a) { CV.morphologyEx(CV.inRange(CV.cvtColor(a, CV::COLOR_BGR2HSV), [0, 40, 60], [25, 180, 255]), CV::MORPH_OPEN, nil) },
  "small" => ->(a) { CV.resize(CV.cvtColor(a, CV::COLOR_BGR2GRAY), [24, 31]) },
  "cut" => ->(a) { CV.copyMakeBorder(a[3...40, (-1..0).step(-1)], 1, 2, 3, 4, CV::BORDER_REFLECT_101) }
}
ARGV.drop(1).each do |spec|
  name, *shapes = spec.split(":")
  shapes = shapes.map { |s| s.split("x").map(&:to_i) }
  [0, 1].each { |c| File.binwrite("#{name}#{c}.onnx", CV.trace(F[name], *shapes, custom: c == 1)) }
  images = shapes.each_with_index.map { |s, i| File.binread("#{name}.in#{i}") }
  File.binwrite("#{name}.out", CV.jit(F[name]).call(*images.zip(shapes).flatten(1)).join)
end
"""


def opencv():
    rng = np.random.default_rng(5)
    images = {n: [rng.integers(0, 256, s, dtype=np.uint8) for s in shapes] for n, shapes in CV_SHAPES.items()}
    for n, xs in images.items():
        for i, x in enumerate(xs):
            x.tofile(f"{n}.in{i}")
    with open("cv.rb", "w") as f:
        f.write(CV_RUBY)
    specs = [":".join([n, *("x".join(map(str, s)) for s in shapes)]) for n, shapes in CV_SHAPES.items()]
    r = subprocess.run(["ruby", "-W0", "cv.rb", os.path.join(RUBY, "cv.rb"), *specs], capture_output=True, text=True)
    if r.returncode:
        return [("cv.rb", r.stderr[-900:])]
    out = []
    for n, f in cv_functions(vision_cv).items():
        f.__name__ = "f"
        shapes = CV_SHAPES[n]
        for c in (0, 1):
            want = vision_cv.trace(f, *shapes, custom=bool(c)).SerializeToString()
            out.append((f"cv2 {n} {'custom' if c else 'lowered'}", "" if read(f"{n}{c}.onnx") == want else "other bytes"))
        got = vision_cv.jit(f)(*images[n])
        got = b"".join(np.asarray(v).tobytes() for v in (got if isinstance(got, (list, tuple)) else [got]))
        out.append((f"cv2 {n} jit", "" if read(f"{n}.out") == got else "other pixels"))
    return out


def probe():
    r = subprocess.run(["ruby", "-W0", "-e", "require ARGV[0]; puts UopGen::Vision::FFmpeg.probe(ARGV[1]).inspect",
                        os.path.join(RUBY, "probe.rb"), video.FFMPEG], capture_output=True, text=True)
    want = "[" + ", ".join(f'"{v}"' if isinstance(v, str) else str(v).lower() for v in vision_ffmpeg.probe(video.FFMPEG)) + "]"
    return [("probe", "" if r.stdout.strip() == want else f"{r.stdout.strip()} {want} {r.stderr[-300:]}")]


def main():
    sys.stdout.reconfigure(line_buffering=True)
    if not all(e in video.ff("-encoders").stdout for e in ("libx264", "ffv1", " aac ")):
        print("this ffmpeg lacks an encoder")
        return 77
    bad = skipped = total = 0

    def count(results):
        nonlocal bad, skipped, total
        for name, why in results:
            total += 1
            if why is None:
                skipped += 1
                print(f"SKIP {name}")
            elif why:
                bad += 1
                print(f"FAIL {name}: {why}")
    with tempfile.TemporaryDirectory() as d:
        os.chdir(d)
        for name, how in video.SOURCES.items():
            video.ff("-v", "error", *how.split(), name)
        with ThreadPoolExecutor(os.cpu_count()) as pool:
            count(pool.map(files, enumerate(video.COMMANDS)))
            count(pool.map(said, video.STATS))
            count(pool.map(refused, video.STATS_REFUSED + video.REFUSED))
        count(models())
        count(opencv())
        count(probe())
    print(f"{total - bad - skipped} of {total - skipped} hold, {skipped} skipped for filters that are not ported")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
