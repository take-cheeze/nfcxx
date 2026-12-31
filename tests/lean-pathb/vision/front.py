#!/usr/bin/env python3
"""The front ends (scripts/vision_ffmpeg.py, scripts/vision_cv.py) against the programs they stand for, and the code of
scripts/uopgen/targets/host_image.rb against ONNX Runtime. Every pixel must be equal.

    front.py [commands] [opencv] [code]     (default: all; FFMPEG=PATH is the ffmpeg to compare with, ONLY=REGEX the commands,
                                            KEEP=FOLDER keeps the compiled code for the next run)

commands: the model of an ffmpeg command, against ffmpeg running that command. opencv: a function traced by vision_cv,
against the same function with cv2. Both by ONNX Runtime and by generated code. code: every filter of check.py and random
chains, compiled for this machine, for AVX2 and for plain x86-64 (the tables and transpositions differ), on 1 to 5 threads.
"""
import functools
import hashlib
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import onnxruntime as ort

import check
import vision_cv
import vision_ffmpeg
import vision_ffmpeg_text
import vision_host
import vision_onnx

FFMPEG = os.environ.get("FFMPEG", "ffmpeg")
bad = count = 0


def expect(name, ok, why=""):
    global bad, count
    count += 1
    if not ok:
        bad += 1
        print(f"FAIL {name[:400]} {why}")


def refused(name, f):
    try:
        f()
        expect(name, False, "is accepted")
    except ValueError:
        expect(name, True)


def kept(build, d):
    """vision_host.build that keeps what it makes in the folder d: the C compiler is most of the time of these tests."""
    with open("/proc/cpuinfo") as i:  # -march=native: the code is for this processor
        cpu = next((x for x in i if x.startswith(("flags", "Features"))), "")

    def f(source, out, flags=None):
        key = os.path.join(d, hashlib.sha256(repr((source, flags, vision_host.FLAGS, vision_host.GATHERS, vision_host.FLOATS, os.environ.get("CC"), cpu)).encode()).hexdigest())
        if not os.path.exists(key):
            build(source, out, flags)
            shutil.copy(out, f"{key}.{os.getpid()}.{threading.get_ident()}")
            os.replace(f"{key}.{os.getpid()}.{threading.get_ident()}", key)
        shutil.copy(key, out)
    return f


if os.environ.get("KEEP"):
    os.makedirs(os.environ["KEEP"], exist_ok=True)
    vision_host.build = kept(vision_host.build, os.environ["KEEP"])


def by_ort(model, images):
    opts = ort.SessionOptions()
    opts.log_severity_level, opts.intra_op_num_threads = 3, 1
    s = ort.InferenceSession(model.SerializeToString(), opts, providers=["CPUExecutionProvider"])
    got = s.run(None, {i.name: x[None, None] if x.ndim == 2 else x[None] for i, x in zip(s.get_inputs(), images)})
    # [1, 1, W, 3 or 4] is one row of colours if the image was, not a plane of 3 or 4 columns
    row = any(x.ndim == 3 and x.shape[0] == 1 for x in images)
    return [v[0, 0] if v.shape[1] == 1 and not (row and v.shape[3] in (3, 4)) else v[0] for v in got]


def by_code(model, images, threads=None):
    """Compiled for one of BUILDS and run on 2 to 5 threads, which the size chooses."""
    threads = threads or sum(i.size for i in images) // 7 % 4 + 2
    how = list(BUILDS)[sum(i.size for i in images) % len(BUILDS)] if os.uname().machine == "x86_64" else "this machine"
    f = vision_host.load(model, threads, BUILDS[how])
    got = f(*images)
    got = list(got) if isinstance(got, tuple) else [got]
    # the rows that are written another way for nfcc, and the resampling loops in asm (which need AVX2), by the same compiler
    if "#ifdef __EDG__\n  for (" in f.source or "\n  IMAGE_FIR(" in f.source or "\n  IMAGE_PICK(" in f.source or "\n  image_transpose(" in f.source or "\n  image_table(" in f.source:
        edg = vision_host.load(model, threads, [*(BUILDS.get(how) or vision_host.FLAGS), "-D__EDG__"])(*images)
        for i, e in enumerate(edg if isinstance(edg, tuple) else [edg]):
            if not np.array_equal(e, got[i]):
                got[i] = e  # which then differs from what is wanted
    return got


def same(got, want):
    return len(got) == len(want) and all(g.shape == w.shape and np.array_equal(g, w) for g, w in zip(got, want))


def standard(model):
    return all(n.domain in ("", "ai.onnx") for n in model.graph.node) and not model.functions


# --- ffmpeg

# The filters of scripts/vision_ffmpeg_float.py, on float planar RGB
FLOAT = ["exposure=1.5:black=0.1", "exposure=-3:black=-1", "colorchannelmixer=.393:.769:.189:0:.349:.686:.168:0:.272:.534:.131", "colorchannelmixer=rr=-1.3:bg=2",
         "colorlevels=rimin=0.1:gimax=0.7:bomin=0.2:romax=0.5", "colorlevels=rimin=0.9:rimax=0.2:gomin=0.8:gomax=0.1",
         "tonemap", "tonemap=clip:param=0.7,tonemap=reinhard:param=0.3", "tonemap=hable:peak=100", "tonemap=mobius:param=0.8:peak=2", "tonemap=linear:param=2.5:peak=4,exposure",
         "split[a][b];[b]exposure=1[c];[a][c]multiply=scale=1.5:offset=-0.25:planes=5"]


def floats(rng, h, w):
    """G, B, R: numbers about 0..1, and in some pixels one that is no number, infinite or large. Only one: of two NaNs, the one
    that comes out of a sum or a product is not the same in all the compilers' code."""
    x = (rng.random((3, h, w)) * 3 - 1).astype(np.float32)
    plain = np.array([0.0, -0.0, 1.0, 1e-6, 1e-7, 10.0, 0.3, 1e-45], np.float32)
    odd = np.array([np.nan, np.inf, -np.inf, 1e30, -1e30], np.float32)
    x = np.where(rng.random((3, h, w)) < .3, rng.choice(plain, (3, h, w)), x)
    y, c = np.nonzero(rng.random((h, w)) < .3)
    x[rng.integers(0, 3, y.size), y, c] = rng.choice(odd, y.size)
    for i, v in enumerate(plain[:w]):
        x[:, 0, i] = v
    return list(x)


G3, G5 = "1 2 1 2 4 2 1 2 1", check.outer([1, 2, 3, 2, 1])
COMMANDS = [("gray", c) for c in (
    "negate", "hflip,vflip", "lut=val*0.8+7", "lut=c0='if(gt(val,100),val-20,2^3^2+val)'", r"lut=c0=clip(val*1.2\,16\,235)",
    "lut=c0=negval", "lut=c0=gammaval(0.7)", "lut=c0=gammaval709(1.5)", "lut=c0=-val^2/255+255", "lut=c0=mod(val\\,16)*16",
    "limiter=20:200", "limiter=max=99", "erosion,dilation=coordinates=255:threshold0=255", "dilation=threshold0=0",
    f"convolution=0m='{G3}'", f"convolution='{G5}':0bias=3", f"convolution=0m={G3.replace(' ', '|')}:0rdiv=1/20",
    "convolution=0m='0 -1 0 -1 5 -1 0 -1 0'", "transpose", "transpose=1", "transpose=dir=cclock", "transpose=clock_flip",
    "crop=20:30", "crop=iw/2:ih/3:5:7", "crop=w=in_w-11:h=ow/2:x=iw-ow:y=(ih-oh)/4", "crop=out_w=oh:out_h=21", "crop=20:30:1000:-5",
    "null,copy,pixdesctest", "realtime=speed=50,cue", "hflip@first,transpose=clock,erosion,lut=val/2,negate", "hflip , vflip , negate")]
COMMANDS += [(f, c) for f in ("yuv420p", "yuv444p", "gbrp") for c in (
    "hflip,negate", "lut=val+9", "lut=c0=255-val:c2=maxval+minval-val", "crop=31:27:3:5", "crop=31:27:3:5:exact=1", "transpose=1,vflip",
    f"convolution=0m='{G3}':1m='{G5}':2bias=4", "erosion=threshold1=0,dilation", "limiter=30:90:planes=5")]
COMMANDS += [("yuv420p", "negate=components=y"), ("yuv422p", "negate=components=u+v,vflip"), ("gbrp", "negate=components=r,lutrgb=g=val/3:b=17"),
             ("yuv444p", "lutyuv=u=128:v=128"), ("yuv422p", "crop=30:21:7:7,hflip"), ("yuv440p", "crop=33:20,negate")]
GRAPHS = [("gray", "[0:v]negate,hflip[a];[a]vflip[out]"), ("gray", "[0]negate"), ("yuv420p", "[a]vflip;[0:v]hflip[a]")]

# The operators of scripts/vision_filters.py: formats, filters. SIZE are frames whose planes have no odd size.
SIZE = (56, 68)
CURVE, COLOURS = (os.path.join(os.path.dirname(os.path.abspath(__file__)), n) for n in ("curve.cube", "colours.cube"))
YUV, GREY = ("yuv420p", "yuv422p", "yuv444p", "yuv440p"), ("gray", "gbrp", "yuv420p", "yuv422p")
# Sources (vision_ffmpeg_sources): graphs that draw their picture, of which one frame is taken, and graphs that put one and the
# video together. "gray" is the format of the input that they do not read
SOURCED = [("gray", f"{n}{':' if '=' in n else '='}s={s},format={f}[out]") for s in ("64x48", "63x47", "17x9") for n, fs in (
    ("color=c=0x3a9fd1@0.4", ("gray", "yuv420p", "yuv422p", "yuv440p", "yuv444p", "yuva420p", "rgb24", "bgra", "argb", "gbrap")),
    ("smptebars", YUV), ("smptehdbars", YUV), ("pal75bars", YUV), ("pal100bars", YUV),
    ("rgbtestsrc", ("rgba", "bgr24", "gbrp")), ("yuvtestsrc", ("yuv444p",)),
    ("zoneplate=kx=300:ky=17:kxy=5:kx2=9:ky2=-7:k0=13:ku=100:kv=-40:xo=3:yo=-5:precision=12", ("yuv444p",))) for f in fs] + [
    ("gray", f"haldclutsrc={n},format={f}[out]") for n in (2, 3, 6) for f in ("rgb24", "abgr", "gbrap")] + [
    ("gray", f"colorchart=preset={p}:patch_size={s}[out]") for p in ("reference", "skintones") for s in ("64x64", "9x9")] + [
    ("gray", "colorchart,format=rgb24[out]"), ("gray", "rgbtestsrc=s=30x20:complement=1,format=rgb24[out]"), ("gray", "smptebars,format=yuv420p,negate,hflip[out]"),
    ("gray", "color=red:s=20x20,format=gray[a];color=blue:s=20x20,format=gray[b];[a][b]hstack[out]")]
MIXED = [(f, c) for f, c in (
    ("yuv420p", "color=red@0.5:s=20x20,format=yuva420p[c];[0:v][c]overlay=4:6:shortest=1[out]"),
    ("yuv420p", "color=navy:s=48x40,format=yuv420p[c];[c][0:v]overlay=W-w:2:shortest=1[out]"),
    ("yuv420p", "smptebars=s=48x40,format=yuv420p[c];[0:v]format=yuv420p[v];[c][v]overlay=10:10:shortest=1[out]"),
    ("yuv420p", "[0:v]format=yuv420p[v];rgbtestsrc=s=48x40,format=rgb24,format=yuv420p[c];[v][c]blend=all_mode=difference:shortest=1[out]"),
    ("yuv420p", "smptehdbars=s=48x40,format=yuv420p[c];[0:v][c]hstack=shortest=1[out]"),
    ("yuv444p", "color=0x123456:s=48x40,format=yuv444p[a];zoneplate=s=48x40:kx2=40:ky2=40,format=yuv444p[b];[0:v][a]blend=all_mode=screen:shortest=1[m];[m][b]blend=all_mode=average:shortest=1[out]"),
    ("gbrp", "haldclutsrc=4,format=gbrp[h];[0:v][h]haldclut=shortest=1[out]"),
    ("yuv420p", "testsrc2=s=64x64,format=yuva420p[c];[0:v]format=yuv420p[v];[v][c]overlay=4:2:shortest=1[out]"),
    ("yuv420p", "testsrc=s=48x40,format=yuv420p[c];[0:v][c]blend=all_mode=average:shortest=1[out]"),
    ("rgb24", "gradients=s=48x40:c0=red:c1=blue:seed=1,format=rgba,format=rgb24[c];[0:v][c]hstack=shortest=1[out]"))]
# Sources whose picture changes with time (vision_ffmpeg_moving), alone: graphs of which the first frames are taken. Their
# frames are drawn in Python and are inputs of the model; what follows them is the model's work
MOVING = [(n, frames) for frames, names in (
    (12, ("testsrc=s=161x75:r=30000/1001:n=2", "testsrc=s=7x5", "testsrc,format=yuv420p,negate",
          "testsrc2=s=199x101:alpha=128,format=yuva420p", "testsrc2=s=130x72:r=3,format=yuv422p", "testsrc2=s=82x78,format=gbrp", "testsrc2=s=66x65,format=bgra",
          "testsrc2=s=9x9,format=rgb24", "testsrc2,format=gray,hflip",
          "cellauto=s=64x40:seed=5,format=gray", "cellauto=p='@ @@':s=33x20:full=0:rule=90,format=gray", "cellauto=p=@@.@:scroll=0:stitch=0:start_full=0,format=gray",
          "life=s=40x30:seed=7,format=gray", "life=s=40x30:seed=7:stitch=0:rule=B36/S23,format=gray", "life=s=40x30:seed=7:mold=10:death_color=red:mold_color=0x008000,format=rgb24",
          "sierpinski=s=81x60:seed=3,format=rgb24", "sierpinski=s=81x60:seed=3:type=triangle:jump=7,format=rgb24",
          "gradients=s=64x48:c0=red:c1=blue:seed=1:speed=0.3", "gradients=s=64x48:c0=red:c1=0x00ff0080:c2=blue:n=3:x0=0:y0=0:x1=60:y1=40:type=radial:speed=1",
          "gradients=s=64x48:c0=red:c1=blue:seed=4:t=circular:speed=0.2", "gradients=s=64x48:c0=white:c1=blue:c2=black:n=3:seed=9:t=spiral,format=rgb24", "mptestsrc=m=1",
          *(f"mptestsrc=t={t}" for t in "dc_luma dc_chroma freq_luma freq_chroma amp_luma amp_chroma cbp mv ring1 ring2".split()))),
    (1, ("allrgb", "allyuv,format=yuv444p", "allyuv,format=gbrp"))) for n in names]

WRITTEN = [(f, c) for fs, cs in (
    (("gray", "yuv420p", "yuv422p", "yuv444p"), (
        "eq", "eq=contrast=1.5:brightness=-0.1", "eq=contrast=-3:saturation=2.5", "eq=gamma=1.7:gamma_r=0.6:gamma_b=1.3", "eq=contrast=9:gamma=0.4:gamma_weight=0.3")),
    (("gbrp", "rgb24", "bgr24"), (
        "colorlevels=rimin=0.1:gimax=0.7:bomin=0.2:romax=0.5", "colorlevels=rimin=0.9:rimax=0.2", "curves=vintage", "curves=all='0/0 0.3/0.7 1/1':interp=pchip",
        "curves=r='0.2/0.9 0.5/0.1 0.8/0.7':g='0.4/0.3':master='0/0.1 1/0.8'", "curves=preset=strong_contrast:blue='0/1 1/0':interp=1", "curves=cross_process,curves=negative",
        "colorchannelmixer=.393:.769:.189:0:.349:.686:.168:0:.272:.534:.131", "colorchannelmixer=rr=-1.3:bg=2", "colorbalance=rs=.3:gm=-.4:bh=.6:rm=1", "colorbalance=bs=-1:gh=-0.77",
        "vibrance=0.7", "vibrance=-1.3:rbal=2:gbal=-3:bbal=0.4:alternate=1", "colorcontrast=rc=.5:gm=-.3:by=1:rcw=.7:gmw=.2:byw=1", "colorcontrast=rc=-.8:rcw=1:pl=.6")),
    (GREY, (
        "boxblur", "boxblur=3:1", "boxblur=lr=min(cw\\,ch)/5:lp=3:cr=1:cp=1", "avgblur", "avgblur=5:sizeY=2", "avgblur=40:planes=5", "median", "median=planes=1",
        "erosion=coordinates=7", "erosion=coordinates=90:threshold0=30:threshold1=9", "dilation=threshold0=9", "dilation=coordinates=129:threshold2=0", "inflate", "inflate=threshold0=20",
        "deflate,inflate=threshold1=0", "deflate=threshold0=3", "prewitt", "prewitt=scale=0.3:delta=17.5", "sobel", "sobel=scale=1.7", "sobel=planes=1:delta=20", "roberts=scale=2:delta=0.1",
        "scharr", "scharr=0xF:3:9", "kirsch", "kirsch=scale=0.2:delta=9", "pixelize", "pixelize=5:7:min", "pixelize=w=9:h=30:mode=max:planes=3", "pixelize=200:200",
        "pad=iw+20:ih+10:4:6", "pad=w=100:h=ow*3/4:x=(ow-iw)/2:y=(oh-ih)/2:color=0x336699", "pad=90:0:-1:0:Orange", "fillborders=4:6:2:8", "fillborders=5:3:7:1:mirror", "fillborders=5:3:7:2:reflect",
        "fillborders=8:6:4:2:mode=wrap", "fillborders=8:6:4:2:mode=fixed:color=red", "fillborders=8:6:4:9:mode=fade:color=0x80c0e0", "field", "field=bottom", "il=d:d", "il=l=i:c=i:ls=1:cs=1",
        "il=d:d:ls=1", "il=ls=1", "lut=val/2,boxblur=1,hflip,avgblur=2,erosion", "setsar=1,setdar=16/9,setfield=tff,median")),
    (YUV, (
        "unsharp", "unsharp=3:7:-1.3:5:5:0.8", "unsharp=13:9:1.5", "hue=s=0", "hue=h=40:s=1.7:b=-2", "hue=H=PI/3", "chromashift=3:-2:-4:1", "chromashift=cbh=-7:crv=6:edge=wrap", "swapuv,shuffleplanes=0:2:1:0",
        "colorcorrect=.1:-.2:.3:.05:1.4", "colorcorrect=saturation=-2", "drawbox=10:12:30:20:red@0.4", "drawbox=x=5:y=3:w=21:h=13:color=yellow:t=fill", "drawbox=7:9:11:13:invert:2,drawgrid=w=11:h=9:c=blue@.3",
        "drawbox=x=-5:y=ih-h-t:w=iw/2:h=0x15:t=5", "drawgrid=x=3:y=1:w=iw/3:h=ih/4:t=2:c=invert", "setrange=full,format=gbrp", "setparams=range=tv:colorspace=bt709,format=rgb24")),
    (("rgb24", "bgr24"), ("drawbox=10:12:30:20:red@0.4", "drawgrid=w=11:h=9:c=blue@.3,drawbox=c=invert:t=4", "field,il=d", "pad=80:70:5:3:teal", "extractplanes=g,avgblur")),
    (("yuv420p", "yuv422p", "yuv444p"), ("colormatrix=bt709:bt601", "colormatrix=smpte240m:bt2020", "colormatrix=bt470:fcc,format=gbrp", "colormatrix=bt601:bt709,scale=40:40,format=rgb24")),
    (("yuv444p", "gbrp"), tuple(f"removegrain={m}:{m}:0:{m}" for m in range(1, 25)) + ("removegrain=13:15:4", "removegrain=5:14", "removegrain=13:14", "dilation,removegrain=19:4:18")),
    (GREY, ("cas", "cas=1", "cas=0.4:planes=1", "scroll=hpos=0.3", "scroll=vpos=.77:hpos=0.5", "scroll=hpos=1:vpos=.01", "swaprect", "swaprect=20:10:3:5:30:40")),
    (("rgb24", "bgr24"), ("swaprect=w=20:h=h:x1=0:y1=0:x2=w-20:y2=0", "huesaturation=40", "huesaturation=-100:.3:-.2:lightness=1", "huesaturation=50:lightness=1:rw=.7:gw=.2:bw=.1", "huesaturation=saturation=-1:strength=100", "huesaturation=90:.5:.1:r+c+b:20",
                          "huesaturation=33:colors=y+g:strength=3.7:rw=.2:gw=.7:bw=.1", "selectivecolor=greens=.5 0 -.33 0:blues=0 .27", "selectivecolor=relative:whites=.1 -.9 .4 .3:neutrals=.2 .2 -.7 -.4:blacks=-1 1 0 1",
                          "selectivecolor=reds=1 -1 .3 .2:yellows=.4 .5 .6 .7:cyans=-.1 -.2 -.3 -.4:magentas=0 0 0 1", "selectivecolor")),
    (("gbrp", "rgb24", "bgr24"), ("colortemperature", "colortemperature=1500", "colortemperature=12000:.7:1", "colortemperature=3300:pl=.4")),
    (YUV, ("colorize", "colorize=200:.8:.3:.6", "colorize=310:0:.7:0")),
    (("yuv420p", "yuv422p", "yuv444p"), ("chromahold=red:.3", "chromahold=0x80a0c0:.1:.3", "chromahold=0x80a0c0:.2:.1:yuv=1")),
    (("gbrp",), ("rgbashift=rh=3:gv=-4:bh=-2", "rgbashift=5:1:-9:0:0:7:edge=wrap", "shuffleplanes=2:0:1:0")),
    (("rgb24", "bgr24", "gbrp"), ("lut1d", "lut1d=interp=nearest", "lut1d=interp=cubic") + tuple(f"lut1d={CURVE}:{i}" for i in ("linear", "cosine", "cubic", "spline", "nearest"))),
    (("rgb24", "bgr24"), ("super2xsai", "hflip,super2xsai,crop=60:60")),
    (("gray", "gbrp", "yuv444p"), ("shufflepixels=seed=3", "shufflepixels=inverse:w=7:s=0", "shufflepixels=m=vertical:h=4:s=4294967295", "shufflepixels=1:1:h=17:s=12")),
    (("rgb24", "gbrp", "yuv422p", "yuv444p"), ("setfield=tff,fieldorder=bff", "setparams=bff,fieldorder", "fieldorder=bff", "setfield=tff,setfield=prog,fieldorder=bff")),
    (("gbrp", "yuv420p", "yuv422p", "yuv444p"), ("pseudocolor=c0=val/2+30:c1=255-val:c2=val", "pseudocolor='if(between(val,50,200),255-val,-1):val:val*1.5:i=1:opacity=.4'",
                                                 "pseudocolor=ymax-val:umin+val/2:val*2:i=2")),
    (("gray",), ("pseudocolor='val*val/99'", "pseudocolor=opacity=.3:c0=255-val"))) for f in fs for c in cs]
# With alpha; stereoscopic; and other operators of scripts/vision_filters_key.py
RGBA, YUVA = ("rgba", "bgra", "argb", "abgr"), ("yuva420p", "yuva422p", "yuva444p")
WRITTEN += [(f, c) for fs, cs in (
    (RGBA, ("null", "negate", "negate=negate_alpha=1", "negate=components=r+a", "lutrgb=r=negval:a=val/3", "hflip,crop=31:27:5:3,transpose", "alphaextract", "extractplanes=r+a[a][b];[a][b]blend=all_mode=average",
            "split[a][b];[b]alphaextract,negate[c];[a][c]alphamerge", "format=gbrp", "format=rgb24,format=bgra", "format=yuv420p", "format=gray", "split[a][b];[b]vflip[c];[a][c]hstack",
            "colorkey", "colorkey=white:.3:.2", "colorkey=0x4080c0:.2,colorhold=red:.4:.1", "colorhold=blue:.5", "despill", "despill=blue:.3:.2:.4:-.6:.1:.5:1", "stereo3d=irl:sbsr", "stereo3d=abl:icr",
            "lut3d", f"lut3d={COLOURS}:interp=trilinear")),
    (("bgr0",), ("null", "hflip", "format=gbrp", "format=yuv444p")),
    (("gbrap",), ("negate", "negate=negate_alpha=1,vflip", "format=rgba", "alphaextract", "lut=c3=negval", "format=gbrp,format=argb", f"lut3d={COLOURS}")),
    (YUVA, ("negate=components=y+a", "negate,hflip", "lutyuv=a=val/2:y=negval", "alphaextract", "vflip,crop=30:20", "lumakey", "lumakey=.5:.2:.1", "lumakey=.9:.3:1", "hsvkey", "hsvkey=30:.5:.5:.3:.2",
            "hsvkey=-30:-.5:.5:.3", "hsvkey=hue=200:sat=-.4:val=-.3:similarity=.1:blend=1", "hsvhold=100:.3:.2:.4:.1", "monochrome", "yaepblur=2:15", "split[a][b];[b]vflip[c];[a][c]vstack", "chromanr=40")),
    (("yuva420p",), ("format=yuv420p", "delogo=10:12:20:15", "chromanr=thres=70:distance=euclidean")), (("yuv444p",), ("format=yuva444p,negate=components=a",)),
    (("yuv420p", "yuv422p", "yuv444p"), ("format=rgba", "format=bgra", "hsvhold", "hsvhold=200:.4:-.3:.3:.3", "hsvhold=30:.4:.6:.5", "edgedetect=mode=canny", "edgedetect=mode=canny:low=.1:high=.4:planes=y+v")),
    (YUV, ("monochrome", "monochrome=.3:-.2:2:.4", "monochrome=cb=-1:cr=1:size=.1:high=1", "chromanr", "chromanr=20:3:2:2:1", "chromanr=100:1:4:1:3:distance=euclidean", "yaepblur", "yaepblur=9:7:1000", "yaepblur=1:1:1",
           "yaepblur=r=20:s=100000", "crop=30:20,yaepblur=14:3:300", "delogo=1:1:20:9", "delogo=11:13:21:17:show=1", "delogo=x=30:y=40:w=25:h=27", "stereo3d=sbsl:abr", "stereo3d=icr:ml", "stereo3d=abr:chl", "stereo3d=icl:chr", "stereo3d=sbs2r:irl")),
    ((*YUV, "gbrp", "yuva420p"), ("maskfun", "maskfun=sum=65535", "maskfun=low=100:high=200:sum=255", "maskfun=50:180:5:77:130", "maskfun=planes=1:sum=200:low=0:high=254:fill=999", "maskfun=planes=0:sum=0", "crop=31:17,maskfun=sum=128")),
    (("rgb24", "bgr24", "gbrp", "rgba", "gbrap"), ("normalize", "normalize=independence=0", "normalize=strength=.3:independence=.6", "normalize=blackpt=red:whitept=blue", "normalize=white:black", "crop=31:17,normalize=strength=0",
           "lutrgb=r=77,normalize", "lutrgb=r=77,normalize=blackpt=white:independence=1", "lutrgb=r=val/4+100:g=val/2,normalize=strength=.9")),
    (("gray",), ("edgedetect", "edgedetect=mode=colormix:high=0:low=0", "edgedetect=low=.05:high=.1", "delogo=3:4:40:50")),
    (("gbrp",), ("edgedetect=mode=colormix", "edgedetect=mode=canny:planes=r+b", "edgedetect=mode=2")),
    (("rgb24", "bgr24", "gbrp"), tuple(f"lut3d={f}interp={i}" for f in ("", f"{COLOURS}:") for i in ("nearest", "trilinear", "tetrahedral", "pyramid", "prism"))),
    (("rgb24", "bgr24"), ("stereo3d", "hflip,stereo3d=sbsl:arcc") + tuple(f"stereo3d={i}:{o}" for i in ("sbsr", "abl", "irr", "icl", "icr") for o in ("arbg", "argg", "arcg", "arch", "arcd", "agmg", "agmh", "agmc", "agmd", "aybg", "aybh", "aybc", "aybd")))) for f in fs for c in cs]
WRITTEN += [("gbrp", f"stereo3d={i}:{o}") for i in ("sbsl", "sbsr", "abl", "ab2r", "irl", "irr", "icl", "icr") for o in ("sbsr", "abl", "irl", "irr", "icl", "icr", "ml", "mr", "chl", "chr") if (i[:2], o[:2]) != ("ir", "ch")]
# Pixels from anywhere (scripts/vision_filters_warp.py), expressions of them (scripts/vision_filters_geq.py), and what 32 bits are too few for
SHIFTED, ANY = ("gray", "yuv420p", "gbrp", "yuva420p"), ("gray", "yuv420p", "yuv422p", "yuv440p", "yuva444p", "gbrap")
WARPED = [(f, c) for fs, cs in (
    (SHIFTED + ("rgb24", "bgra", "argb"), ("rotate=.3", "rotate=-2:bilinear=0:c=0x80c040@.5", "rotate=PI/6:ow=rotw(PI/6):oh=roth(PI/6)", "rotate=PI/2:oh=iw:ow=ih", "rotate=PI", "rotate=3*PI/2:oh=iw:ow=ih", "rotate=9:out_w=30:out_h=ow*2:c=red")),
    (ANY, ("shear=.3:.2", "shear=-1.2:.7:interp=nearest:c=blue@.3", "lenscorrection=k1=-.2:k2=.1", "lenscorrection=.3:.6:.5:-.4:i=bilinear:fc=red@.5", "perspective=5:3:W-7:4:2:H-3:W-4:H", "perspective=5:3:W-7:4:2:H-3:W-4:H:cubic:destination",
           "perspective=-9:3:W+7:4:2:H-3:W-4:H:interpolation=cubic", "perspective=x0=9:y3=H*.8:sense=destination")),
    (("gray", "yuv420p", "yuv422p", "rgb24", "bgr24"), ("vignette=dither=0", "vignette=PI/3:w/3:h*.6:dither=0", "vignette=dither=0:mode=backward")),
    (ANY, ("deband", "deband=.3:.2:.1:.3:9", "deband=.3:.2:.1:.3:-7:-1:0", "deband=range=0", 
           "guided", "guided=5:.03:fast:2:planes=7", "guided=radius=1:eps=.5:planes=2")),
    (("yuv444p", "yuva444p", "gbrp", "gbrap"), ("deband=.3:.2:.1:.3:c=1", "deband=.3:.2:.1:.3:9:-2:0:1")),
    (("gray", "yuv420p", "yuv422p", "yuv440p", "yuv444p", "gbrp"), ("gradfun", "gradfun=5:7", "gradfun=.51:32", "gradfun=strength=25:radius=4")),
    (ANY[1:], ("noise=alls=20", "noise=c0s=30:c0f=p:c1s=9", "noise=alls=40:allf=u+p:all_seed=9", "noise=c1s=7:c1f=u")),
    (("yuva420p", "yuva422p", "yuva444p"), ("chromakey=green:.3", "chromakey=red:.3:.2", "chromakey=0x804020:.2:.1:yuv=1")),
    (("yuv420p", "yuv422p", "yuv444p"), (
        "colorspace=iall=bt709:all=bt2020", "colorspace=iall=bt601-6-525:all=bt709:format=yuv420p", "colorspace=bt709:iall=bt709:irange=tv:range=pc", "colorspace=smpte240m:iall=bt470m:wpadapt=vonkries",
        "colorspace=bt470bg:iall=bt470m:wpadapt=identity:format=yuv444p", "colorspace=bt709:iall=bt601-6-625:fast=1", "colorspace=ispace=bt709:iprimaries=smpte431:itrc=srgb:space=bt2020nc:primaries=film:trc=linear",
        "colorspace=bt709:iall=bt709:format=yuv422p", "colorspace=bt2020:iall=bt709,format=gbrp")),
    (("gray", "yuv420p", "yuv422p", "yuva420p"), (
        "geq='p(X,Y)*0.7+20'", "geq='lum(X+5*sin(Y/7),Y)':cb=128:cr='cr(X,Y)'", "geq=lum='p(W-X,H-Y)':interpolation=nearest", "geq='X*Y/7':cr=lum(X*W/SW\\,Y)", "geq='255*sin(hypot(X-W/2,Y-H/2)/9)'", "geq='p(p(X,Y)/8,Y)'",
        "geq='abs(p(X,Y)-p(X+1.5,Y+.25))'", "geq='mod(p(X,Y)+X,17)*3'", "geq='round(p(X+.5,Y)/3)*3+trunc(p(X,Y+.5)-90)+ceil(p(X+.3,Y))'", "geq='sqrt(p(X,Y)^2+p(X+1,Y)^2)'", "geq='clip(p(X+.5,Y)*2,16,235)-lerp(p(X,Y),p(Y,X),.3)'",
        "geq='between(p(X+.5,Y),50,100)*p(X,Y)+ifnot(lt(p(X,Y),p(X+1,Y)),9)'", "geq='p(X*1.3-3,Y*.7)'", "geq='p(X+Y/3,Y-X/3)':a=alpha(X\\,Y)*X/W", "geq='lum(X,Y)*(1-X/W*SW)'", "geq='p(X,Y)*hypot(X,Y)/50'", "geq='p(X,Y)*3-900-gauss(X/9)*50'",
        "geq='sgn(p(X,Y)-p(X+1,Y))*40+max(p(X,Y),p(X,Y+1))-min(p(X,Y),p(X+1,Y))'", "geq='if(gte(p(X,Y),p(X+1,Y)),eq(p(X,Y),p(X,Y+1))*99,lte(p(X,Y),p(X,Y+1))*7+not(p(X+1,Y))*3)'", "geq='pow(p(X,Y),1.1)'")),
    (("gbrp", "gbrap"), ("geq=r='b(X,Y)':g='(r(X,Y)+b(X,Y))/2':b='hypot(X-W/2,Y-H/2)'", "geq=g='255-g(X,Y)'", "geq=b='g(X/2,Y/2)':i=n")),
    (("gray", "yuv420p", "rgb24", "bgra"), ("perms=random,hflip", "fifo,perms=ro:3,fifo"))) for f in fs for c in cs]
# Blocks' edges smoothed (scripts/vision_filters_spatial.py): widths that leave the last edge all of its pixels
WARPED += [(f, c) for fs, cs in (
    (("gray", "yuv444p", "gbrp", "gbrap"), ("deblock", "deblock=weak:block=4:alpha=.6:beta=.4:gamma=.4", "deblock=block=7:alpha=1:beta=.2:gamma=.2:delta=.2", "deblock=block=16:alpha=.5:beta=.3:gamma=.3:delta=.3:planes=5",
                                            "crop=48:12,deblock=alpha=.5", "crop=8:40,deblock=alpha=.5:beta=.5:gamma=.5:delta=.5")),
    (("yuv420p", "yuva422p"), ("deblock=weak:alpha=.3:beta=.2:gamma=.2", "crop=48:40,deblock=block=12:alpha=.5:beta=.3:gamma=.3:delta=.3"))) for f in fs for c in cs]
# Recursive filters (the Scans of scripts/vision_ints.py, lrec and dblur_rows)
WARPED += [(f, c) for fs, cs in (
    (("gray", "gbrp"), ("bilateral", "bilateral=sigmaS=20:sigmaR=.3:planes=7", "bilateral=sigmaS=512:sigmaR=1", "bilateral=sigmaS=0", "crop=1:9,bilateral=sigmaS=3", "crop=9:1,bilateral=sigmaS=3",
                        "dblur", "dblur=angle=135:radius=12", "dblur=angle=0:radius=3", "dblur=angle=270:radius=300", "crop=1:9,dblur", "crop=9:1,dblur=angle=100", "crop=9:2,dblur=radius=8")),
    (("yuv420p", "yuva422p", "gbrap"), ("bilateral=sigmaS=4:sigmaR=.2:planes=15", "bilateral=sigmaS=9:planes=2", "dblur=angle=200:radius=7:planes=5"))) for f in fs for c in cs]
# Noise taken away (scripts/vision_filters_denoise.py), and pictures of a sphere (scripts/vision_filters_360.py)
KINDS = "e he c3x2 c6x1 c1x6 flat sg fisheye dfisheye cylindrical mercator ball".split()
WARPED += [(f, c) for fs, cs in (
    (("gray", "yuv420p", "yuv440p", "gbrp"), ("bitplanenoise=1:1", "bitplanenoise=bitplane=6:filter=1", "pp7=5", "pp7=40:hard", "pp7=qp=9:mode=soft", "nlmeans=3:3:0:5", "nlmeans=s=9:p=5:pc=3:r=3:rc=6")),
    (("gray", "yuv422p", "yuva420p", "gbrap"), ("vaguedenoiser", "vaguedenoiser=9:hard:3:60", "vaguedenoiser=threshold=30:method=soft:percent=100:planes=5", "vaguedenoiser=4:nsteps=1:planes=1")),
    (("yuv420p", "yuv422p", "yuva444p"), ("owdenoise", "owdenoise=ls=20:cs=3", "owdenoise=ls=0", "owdenoise=16:.5:300")),
    (("yuv444p",), ("owdenoise=ls=20:cs=0",)),
    (("gbrp",), ("dctdnoiz=s=4.5",)),  # one case: its C takes most of a minute to compile
    (("gray",), tuple(f"v360={k}:e:w=60:h=40:yaw={i * 31 - 170}:pitch={i * 9 - 40}" for i, k in enumerate(KINDS)) + tuple(f"v360=e:{k}:interp={i}:w=60:h=44:roll=40" for k in KINDS for i in ("near", "cubic"))),
    (("yuv420p", "yuv422p", "yuva444p", "gbrp"), ("v360", "v360=e:flat:lagrange9", "v360=c3x2:c6x1:sp16:in_forder=dlrbfu:in_frot=012301:out_forder=bfdulr:out_frot=321000:in_pad=.05:fout_pad=2", "v360=e:flat:in_stereo=sbs:h_fov=100:v_fov=70:ih_flip=1",
                                                  "v360=dfisheye:e:in_stereo=tb:d_flip=1:h_offset=.2:id_fov=200", "v360=e:sg:in_trans=1:out_trans=1:h_flip=1:v_flip=1:d_fov=230", "v360=flat:fisheye:iv_flip=1:v_offset=-.3:rorder=ryp:yaw=20:roll=9"))) for f in fs for c in cs]
FEW = [(f, c) for fs, cs in ((RGBA, ("epx=2", "epx")), (("bgra",), ("hqx=2", "hqx", "hqx=4")), (("bgr0",), ("xbr=2", "xbr", "xbr=4"))) for f in fs for c in cs]  # for pictures of few colours

# Several branches. In a graph %s is the mode, or what is under test.
MODES = """addition grainmerge and average burn darken difference grainextract divide dodge exclusion extremity freeze glow hardlight hardmix heat lighten linearlight multiply
multiply128 negation normal or overlay phoenix pinlight reflect screen softlight subtract vividlight xor softdifference geometric harmonic hardoverlay""".split()
TWO = "split[a][b];[b]vflip,lut=255-val[c];[a][c]"
BRANCHES = [(f, TWO + c) for f in ("gray", "gbrp", "yuv420p") for c in (
    "blend=all_mode=normal:all_opacity=0.3", "blend=c0_mode=screen:c0_opacity=.7:c1_mode=lighten", "blend=all_expr='A*0.7+B*.3'", "blend=c0_expr=if(gt(A\\,B)\\,A\\,B):c1_expr=(TOP+BOTTOM)/2",
    "lut2='(x+y)/2':c1=max(x\\,y)", "lut2=c0=abs(x-y)+w/10", "hstack", "vstack,hflip", "maskedthreshold=40", "maskedthreshold=mode=diff:threshold=20:planes=1")]
PAIRS = [("gray", f"split[a][b];[b]transpose[c];[a][c]blend=all_mode={m}{o}") for m in MODES for o in ("", ":all_opacity=0.6")]  # of all pixels
PAIRS += [("gray", "split[a][b];[b]transpose[c];[a][c]" + c) for c in ("blend=all_mode=glow:all_opacity=0", "maskedthreshold=9", "maskedthreshold=9:1:diff", "blend=all_opacity=.77")]
BRANCHES += [(f, "split=3[a][b][c];[b]vflip[d];[c]hflip,avgblur[e];[a][d][e]" + c) for f in ("gray", "yuv422p", "gbrp") for c in (
    "maskedmin", "maskedmax=planes=1", "maskedmerge", "hstack=3", "vstack=inputs=3", "xstack=inputs=3:layout=0_0|w0_0|0_h0:fill=blue", "xstack=inputs=3:layout=0_0|0_h0|0_h0+h1")]
THREE = "split=3[a][b][c];[b]vflip[d];[c]hflip,avgblur[e];[a][d][e]"
BRANCHES += [(f, THREE + c) for f in ("gray", "yuv420p", "gbrp") for c in ("xmedian", "xmedian=percentile=.9:planes=5", "mix=3", "mix=inputs=3:weights=1 -.4 2:scale=.3", "mix=3:3 1:planes=2",
                                                                         "maskedclamp=3:9", "maskedclamp=planes=1", "limitdiff=.1:3:1", "limitdiff=reference=1:elasticity=0.5:threshold=.3")]
BRANCHES += [(f, TWO + c) for f in ("gray", "yuv420p", "yuv440p", "yuv422p", "gbrp") for c in ("framepack=sbs", "framepack=tab", "framepack=lines", "framepack=columns", "mix", "limitdiff=.2:4", "limitdiff=.4:1.7:planes=1")]
BRANCHES += [("rgb24", TWO + c) for c in ("mix", "mix=weights=3 1:planes=1", "mix=planes=2")]
BRANCHES += [(f, TWO + c) for f in ("yuv444p", "gbrp") for c in ("premultiply", "unpremultiply", "premultiply=planes=2")]
BRANCHES += [("yuv444p", "setrange=pc," + TWO + "premultiply"), ("yuv420p", "scale=out_range=full,format=yuv444p," + TWO + "unpremultiply")]
BRANCHES += [("gray", "split=5[a][b][c][d][e];[b]vflip[f];[c]lut=val/2[g];[d]negate[h];[e]hflip[i];[a][f][g][h]" + c) for c in ("[i]xmedian=5", "[i]mix=5:weights=1 2 3", "[i]xmedian=5:percentile=0")]
BRANCHES += [("gray", "split=4[a][b][c][d];[b]vflip[f];[c]lut=val/2[g];[d]negate[h];[a][f][g][h]xmedian=4" + c) for c in ("", ":percentile=1", ":percentile=.2")]
PAIRS += [("gray", "split[a][b];[b]transpose[c];[a][c]" + c) for c in ("premultiply", "unpremultiply", "limitdiff=.3:2.2", "mix=weights=1 .37", "maskedthreshold=40")]
PAIRS += [("yuv444p", "split[a][b];[b]transpose[c];[a][c]" + c) for c in ("premultiply", "unpremultiply")]
BRANCHES += [("yuv420p", "split=4[a][b][c][d];[b]vflip[e];[c]lut=val/2[f];[d]negate[g];[a][e][f][g]" + c) for c in ("threshold", "xstack=inputs=4:grid=2x2")]
BRANCHES += [(f"yuv{n}p", f"split[a][b];[b]crop=24:20,negate[c];[a][c]overlay={c}:format=yuv{n}") for n in (420, 422, 444) for c in ("5:7", "x=W-w-3:y=(H-h)/2", "-10:-3", "W-9:H-7", "500:0")]
# overlay with alpha: the alpha is the luma, turned over, and the main image a corner of the frame
BRANCHES += [(f, f"split=3[a][b][c];[a]crop={size}:exact=1[u];[b]format={'gbrap' if f == 'gbrp' else 'yuva' + f[3:]}[v];[c]vflip,extractplanes={'g' if f == 'gbrp' else 'y'}[m];"
              f"[v][m]alphamerge[o];[u][o]overlay={at}:format={'gbrp' if f == 'gbrp' else f[:6]}{pm}")
             for f in ("yuv420p", "yuv422p", "yuv444p", "gbrp") for size in ("iw:ih", "27:21") for at in ("5:7", "-11:-6", "500:0") for pm in ("", ":alpha=premultiplied")]
BRANCHES += [(f, f"split=3[a][b][c];[a]crop={size}:exact=1[u];[b]format={over}[v];[c]vflip,extractplanes=g,format=gray[m];[v][m]alphamerge[o];[u][o]overlay={at}:format=rgb{pm}")
             for f, over in (("rgb24", "rgba"), ("rgb24", "abgr"), ("bgr24", "bgra"), ("bgr24", "argb")) for size, at in (("iw:ih", "3:5"), ("27:21", "-11:-6")) for pm in ("", ":alpha=premultiplied")]
BRANCHES += [("yuv420p", c) for c in (
    "extractplanes=y", "extractplanes=u+v[a][b];[a][b]hstack", "extractplanes=y+u+v[y][u][v];[v]negate[w];[y][u][w]mergeplanes=0x001020:yuv420p", "split[a][b];[b]swapuv[c];[a][c]mergeplanes=0x000112:yuv420p",
    "split[a][b];[b]scale=iw/2:ih/2,hflip[c];[a][c]overlay=W-w:H-h", "split[a],hflip[b];[b][a]vstack", "format=gbrp,extractplanes=r+g+b[r][g][b];[r][g][b]mergeplanes=0x102000:format=gbrp,format=yuv444p",
    "split[a][b];[a]format=gray[c];[b]format=gray,sobel[d];[c][d]blend=all_mode=lighten", "split[a][b];[a]boxblur=2[c];[b][c]blend=all_mode=grainextract,format=yuv444p")]
SMOOTH = "split=3[a][b][c];[b]lut=val/4+90[d];[c]hflip,lut=val/8+110[e];[a][d][e]"
BRANCHES += [(f, SMOOTH + "displace" + c) for f in ("gray", "yuv420p", "yuv422p", "gbrp", "yuva444p", "rgb24", "bgra") for c in ("", "=blank", "=wrap", "=mirror")]
BRANCHES += [(f, "split=3[a][b][c];[a][b][c]displace=edge=mirror") for f in ("gray", "argb")]
BRANCHES += [(f, "split[a][b];[b]crop=27:27:3:3[c];[a][c]haldclut" + c) for f in ("gbrp", "rgb24", "bgra", "gbrap") for c in ("", "=interp=nearest", "=interp=trilinear", "=interp=prism", "=interp=pyramid")]
BRANCHES += [("yuv444p", "format=gbrp,split[a][b];[b]format=gbrp,crop=30:27[c];[a][c]haldclut")]
BRANCHES += [(f, "split[a][b];[b]hflip[c];[a][c]guided=guidance=on" + c) for f in ("gray", "yuv420p", "gbrp") for c in ("", ":planes=3:eps=.002", ":mode=fast:radius=9:sub=3")]
BRANCHES += [(f, "split[a][b];[b]crop=20:30[c];[a][c]scale2ref=" + c + "[d][e];[d]pad=60:70[f];[e]pad=60:70[g];[f][g]hstack") for f in ("gray", "yuv420p", "rgb24") for c in ("iw:-2", "main_w:main_h/2", "w=oh*main_a:h=ih", "20:30:flags=area")]


# The element of morpho is the second input: its pixels of 128 and more. All the sizes and modes, and an element with nothing in it
BRANCHES += [(f, f"split[a][b];[b]crop={size}:7:9[c];[a][c]morpho={mode}") for f in ("gray", "gbrp", "yuv444p") for size in ("3:3", "5:4", "1:1", "7:2")
             for mode in ("erode", "dilate", "open", "close", "gradient", "tophat", "blackhat")]
BRANCHES += [("yuv420p", "split[a][b];[b]crop=10:6:4:8[c];[a][c]morpho=" + c) for c in ("open", "gradient:planes=2", "dilate:planes=1")]
BRANCHES += [("gray", "split[a][b];[b]crop=11:11:5:6[c];[a][c]morpho=open")]  # the largest element that has a model
BRANCHES += [("gray", "split[a][b];[b]crop=3:3,lut=" + c + "[d];[a][d]morpho=blackhat") for c in ("0", "127", "128")]


# varblur: the radius of every pixel from the second input, noise or a picture, with the radii between whole ones
BRANCHES += [(f, "split[a][b];[b]" + second + "[c];[a][c]varblur" + c) for f in ("gray", "yuv420p", "gbrp") for second in ("negate", "hflip", "lut=val/16")
             for c in ("", "=max_r=3", "=min_r=2:max_r=20", "=min_r=7:max_r=2:planes=1", "=max_r=255")]


# The filters that count pixels
BRANCHES += [(f, "histeq" + o) for f in ("rgb24", "bgr24", "argb", "rgba", "abgr", "bgra")
             for o in ("", "=strength=1:intensity=1", "=.6:.02", "=strength=0:intensity=.5", "=.9:.9")]
BRANCHES += [(f, "split[a][b];[b]" + second + "[c];[a][c]midequalizer" + o) for f in ("gray", "yuv420p", "yuv444p", "gbrp")
             for second in ("negate", "lut=val/3", "hflip") for o in ("", "=planes=1")]
BRANCHES += [(f, "histogram" + o) for f in ("gray", "yuv420p", "yuv422p", "yuv444p", "gbrp")
             for o in ("", "=level_height=50:scale_height=3", "=display_mode=overlay", "=display_mode=parade:components=5", "=colors_mode=blackonwhite",
                       "=colors_mode=coloronwhite", "=colors_mode=blackoncolor:d=parade", "=colors_mode=grayoncolor", "=300:20:stack:linear:7")
             if f != "gray" or "components" not in o]
BRANCHES += [(f, "waveform" + o) for f in ("gray", "yuv420p", "yuv422p", "yuv444p", "gbrp")
             for o in ("", "=mode=row", "=mirror=0:intensity=.5", "=display=overlay", "=display=parade:mode=row:mirror=0", "=intensity=1",
                       *(("=components=7", "=components=7:display=parade", "=components=7:mode=row", "=components=5:display=overlay", "=column:.1:1:stack:6")
                         if f != "gray" else ()))]
BRANCHES += [(f, "vectorscope" + o) for f in ("yuv420p", "yuv422p", "yuv444p", "gbrp")
             for o in ("", "=intensity=.1", "=color", "=color2", "=mode=color3:intensity=.02", "=color5", "=x=2:y=1",
                       *(("=color:x=0:y=2", "=color5:x=1:y=0") if f in ("yuv444p", "gbrp") else ()))]
BRANCHES += [(f, v + ",format=rgb24") for f in ("yuv420p", "gray") for v in ("waveform", "histogram=level_height=60", "vectorscope=color")
             if f != "gray" or v != "vectorscope=color"]


# datascope: the numbers of the pixels, in every mode and pixel format, with the axes and part of a picture
BRANCHES += [(f, "datascope=s=" + o) for f in ("gray", "gbrp", "yuv420p", "yuv422p", "yuv444p", "yuv440p", "rgb24", "bgr24", "rgba", "bgra", "argb",
                                             "abgr", "bgr0", "gbrap", "yuva420p", "yuva422p", "yuva444p")
             for o in ("96x61", "101x72:mode=color:axis=1", "99x70:mode=color2:format=dec", "120x80:x=3:y=2:mode=color2:axis=1:opacity=.3",
                       "64x48:components=10:format=dec:mode=color")]
BRANCHES += [("yuv420p", "datascope=s=11x134:mode=color2"), ("rgba", "datascope=s=24x30:mode=color:axis=1"),
             ("yuv444p", "datascope=s=640x360:x=50:y=60"), ("rgb24", "datascope=s=200x100:components=4:opacity=1")]

# The blurs that go by a second picture of the frame, which swscale makes, and what is the mean around a logo
BRANCHES += [(f, "smartblur" + o) for f in ("gray", "yuv420p", "yuv422p", "yuv444p", "yuv440p")
             for o in ("", "=2:.8", "=1.5:-.7", "=5:-1:0", "=.1:1", "=1:1:10", "=3:.5:-8", "=2:1:30:1:-1:-30", "=lr=4:ls=1:cr=.5:cs=.3:ct=3")]
BRANCHES += [(f, "sab" + o) for f in ("yuv420p", "yuv422p", "yuv444p")
             for o in ("", "=2", "=4:2:100", "=.1:.1:.1", "=1.3:.7:5", "=lr=3:lpfr=2:ls=20:cr=1:cpfr=.3:cs=2")]


def logo_masks(folder):
    """(size, path) of masks for removelogo: boxes, specks, one that is all logo and one that has none."""
    for i, (w, h) in enumerate(((64, 48), (30, 22), (54, 38), (20, 16), (40, 30), (24, 26))):
        rng = np.random.default_rng(i)
        mask = np.zeros((h, w), np.uint8)
        for y, x in ((0, 0), (h // 2, w // 3), (h // 4, w - 7)):
            mask[y:y + h // 3 + i, x:x + w // 4 + i] = 17 + 40 * i
        if i == 1:
            mask[rng.random((h, w)) < .05] = 200
        if i in (3, 5):
            mask[:] = 255 if i == 3 else 16
        path = os.path.join(folder, f"logo{i}.pgm")
        with open(path, "wb") as f:
            f.write(b"P5\n%d %d\n255\n" % (w, h) + mask.tobytes())
        yield (w, h), path


# Conversions and scaling, with what follows the filters on the command line
SCALES = [(f, c, "") for f, c in (
    ("yuv420p", "scale=97:41"), ("yuv420p", "scale=iw*2:ih*2:flags=bilinear"), ("yuv420p", "scale=20:-2"), ("yuv420p", "scale=w=-4:h=in_h/2"),
    ("yuv420p", "scale=hd720:force_original_aspect_ratio=decrease,crop=100:80"), ("yuv422p", "scale=60:60:force_original_aspect_ratio=increase:force_divisible_by=8"),
    ("yuv420p", "scale=40x30,negate"), ("yuv420p", "scale=w=trunc(ih/3)*2:h=ow/a"), ("gbrp", "scale=33:0"),
    ("yuv420p", "format=gray,scale=30:30"), ("yuv420p", "scale=30:30,hflip,format=gray"), ("yuv420p", "scale=30:30,format=gbrp,negate=components=r"),
    ("yuv420p", "scale=31:30:flags=lanczos:param0=2,scale=50:50:flags=bicubic:param0=0:param1=0.75"), ("yuv420p", "scale=out_range=full,scale=40:40"),
    ("yuv420p", "scale=in_range=tv:out_range=pc,format=yuv444p,scale=31:29"), ("yuv420p", "scale=in_range=full,format=gbrp"),
    ("rgb24", "scale=out_color_matrix=bt709:flags=accurate_rnd+full_chroma_int,format=yuv444p"),
    ("yuv444p", "scale=in_color_matrix=bt709,format=gbrp"), ("yuv420p", "scale=50:44:in_color_matrix=bt2020:flags=+full_chroma_int,format=bgr24"),
    ("gbrp", "crop=52:66,scale=in_color_matrix=smpte240m,format=yuv420p,negate"), ("rgb24", "hflip,transpose=1,crop=20:21,negate,lutrgb=r=val/2"), ("bgr24", "lut=c0=val/2,vflip"),
    ("rgb24", "format=gbrp,erosion,format=rgb24"), ("bgr24", "format=rgb24"), ("yuv420p", "format=yuv422p|yuv420p"), ("yuv440p", "format=yuv420p"), ("yuv422p", "noformat=yuv420p|gray,hflip"), ("gray", "noformat=yuv420p"), ("yuv420p", "scale=40:30,noformat=gbrp"),
    ("yuv422p", "crop=52:66,format=rgb24"), ("yuv420p", "crop=52:66,format=bgr24"), ("yuv444p", "format=rgb24"), ("gray", "format=rgb24,format=gray"))]
SCALES += [("yuv420p", "", "-s 40x30"), ("yuv420p", "hflip", "-s 40x30 -pix_fmt gbrp"), ("gbrp", "crop=52:67", "-pix_fmt yuv420p -sws_flags area"),
           ("yuv420p", "scale=30:20,format=yuv444p", "-sws_flags bilinear+accurate_rnd"), ("yuv420p", "scale=30:20:flags=area", "-s 41x31 -sws_flags lanczos")]


def random_scales(r):
    """Chains of conversions and scaling with all flags, for frames of a random size."""
    formats = ["gray", "yuv420p", "yuv422p", "yuv444p", "yuv440p", "gbrp", "rgb24", "bgr24"]
    for _ in range(int(os.environ.get("SCALES", "150"))):
        size, parts = (r.randint(8, 150), r.randint(8, 70)), []
        for _ in range(r.randint(1, 3)):
            kind = r.choice(["scale", "scale", "scale", "format", "plain"])
            if kind == "scale":
                o = r.choice(["", f"{r.randint(8, 150)}:{r.randint(8, 70)}", f"iw:{r.randint(8, 70)}", f"{r.randint(8, 150)}:ih", f"{r.randint(8, 100)}:-1"])
                o = [o] if o else []
                if r.random() < .7:
                    flags = r.choice(["bicubic", "bilinear", "neighbor", "area", "bicublin", "gauss", "sinc", "lanczos", "spline", "experimental"])
                    o.append(f"flags={flags}{r.choice(['', '', '+accurate_rnd', '+bitexact', '+full_chroma_int', '+full_chroma_inp'])}")
                for k, vs in (("in_range", ("full", "limited")), ("out_range", ("full", "limited")), ("in_color_matrix", ("bt709", "bt2020", "fcc"))):
                    if r.random() < .15:
                        o.append(f"{k}={r.choice(vs)}")
                parts.append("scale=" + ":".join(o) if o else "scale")
            elif kind == "plain":
                parts.append(r.choice(["hflip", "negate", "crop=iw-2:ih-3"]))
            if kind != "plain" and r.random() < .7:
                parts.append("format=" + r.choice(formats))
        yield r.choice(formats), ",".join(parts), "-vf", "", size


def random_filters(r):
    """The operators of vision_filters with random options, two or three in a row, for frames of a random size."""
    def n(*of):
        return r.randint(*of)

    def x(lo, hi):
        return f"{r.uniform(lo, hi):.3f}"

    def some(names, value):
        return ":".join(f"{k}={value()}" for k in names.split() if r.random() < .5)

    def place():
        return r.choice([str(n(-20, 90)), "(W-w)/2", "ih-20", "iw/3", "0"])
    colour = lambda: r.choice(["red", "0x123456", "#fedcba@0.3", "white@0.77", "navy@.5"])  # noqa: E731
    make = {
        "eq": lambda: some("contrast brightness saturation gamma gamma_r gamma_g gamma_b gamma_weight", lambda: x(-1, 3)),
        "boxblur": lambda: f"{n(0, 6)}:{n(0, 3)}:{n(0, 4)}:{n(0, 3)}", "avgblur": lambda: f"{n(1, 30)}:{n(1, 15)}:{n(0, 30)}",
        "unsharp": lambda: f"{n(1, 7) * 2 + 1}:{n(1, 5) * 2 + 1}:{x(-2, 5)}:{n(1, 5) * 2 + 1}:{n(1, 5) * 2 + 1}:{x(-2, 5)}",
        "erosion": lambda: f"{n(0, 255)}:{n(0, 99)}:{n(0, 300)}", "dilation": lambda: f"{n(0, 255)}:{n(0, 99)}:{n(0, 300)}",
        "inflate": lambda: f"{n(0, 9)}:{n(0, 300)}", "deflate": lambda: f"{n(0, 9)}:{n(0, 300)}",
        "prewitt": lambda: f"{n(1, 15)}:{x(0, 3)}:{x(-60, 60)}", "roberts": lambda: f"15:{x(0, 9)}:{x(-60, 60)}", "scharr": lambda: f"7:{x(0, 3)}:{x(-60, 60)}",
        "kirsch": lambda: f"15:{x(0, 1)}:{x(-60, 60)}", "sobel": lambda: f"15:{x(0, 3)}", "pixelize": lambda: f"{n(1, 40)}:{n(1, 40)}:{r.choice(['avg', 'min', 'max'])}",
        "pad": lambda: f"iw+{n(0, 30)}:ih+{n(0, 30)}:{n(0, 15)}:{n(0, 15)}:{colour()}",
        "fillborders": lambda: f"{n(0, 9)}:{n(0, 9)}:{n(0, 9)}:{n(0, 9)}:{r.choice('smear mirror fixed reflect wrap fade'.split())}:{colour()}",
        "chromashift": lambda: ":".join(str(n(-9, 9)) for _ in range(4)) + r.choice([":wrap", ""]), "rgbashift": lambda: ":".join(str(n(-9, 9)) for _ in range(6)) + ":0:0" + r.choice([":wrap", ""]),
        "field": lambda: r.choice(["top", "bottom"]), "il": lambda: f"{r.choice('nid')}one:{r.choice('id')}".replace("ione", "i").replace("done", "d") + r.choice(["", ":ls=1", ":cs=1"]),
        "drawbox": lambda: f"{n(-9, 40)}:{n(-9, 40)}:{n(0, 50)}:{n(0, 50)}:{r.choice([colour(), 'invert'])}:{n(1, 9)}",
        "drawgrid": lambda: f"{n(-9, 40)}:{n(-9, 40)}:{n(3, 50)}:{n(3, 50)}:{r.choice([colour(), 'invert'])}:{n(1, 5)}",
        "hue": lambda: f"h={x(-400, 400)}:s={x(-10, 10)}:b={x(-10, 10)}", "colorcorrect": lambda: ":".join(x(-1, 1) for _ in range(4)) + ":" + x(-3, 3),
        "colormatrix": lambda: "{}:{}".format(*r.sample(["bt709", "fcc", "bt601", "smpte240m", "bt2020"], 2)), "colorlevels": lambda: some("rimin gimin bimin romin bomin", lambda: x(0, .4)) + ":gimax=" + x(.5, 1),
        "curves": lambda: f"all='0/{x(0, 1)} {x(.1, .4)}/{x(0, 1)} {x(.5, .9)}/{x(0, 1)} 1/{x(0, 1)}':interp={r.choice(['natural', 'pchip'])}",
        "colorchannelmixer": lambda: some("rr rg rb gr gg gb br bg bb", lambda: x(-2, 2)), "colorbalance": lambda: some("rs gs bs rm gm bm rh gh bh", lambda: x(-1, 1)),
        "vibrance": lambda: f"{x(-2, 2)}:{x(-3, 3)}:{x(-3, 3)}:{x(-3, 3)}:alternate={n(0, 1)}", "colorcontrast": lambda: f"{x(-1, 1)}:{x(-1, 1)}:{x(-1, 1)}:{x(0, 1)}:{x(0, 1)}:{x(0, 1)}:{x(0, 1)}",
        "removegrain": lambda: ":".join(str(n(0, 24)) for _ in range(3)), "cas": lambda: x(0, 1), "scroll": lambda: f"hpos={x(0, 1)}:vpos={x(0, 1)}",
        "swaprect": lambda: f"{n(1, 40)}:{n(1, 30)}:{n(0, 60)}:{n(0, 60)}:{n(0, 60)}:{n(0, 60)}", "colortemperature": lambda: f"{n(1000, 40000)}:{x(0, 1)}:{x(0, 1)}",
        "colorize": lambda: f"{x(0, 360)}:{x(0, 1)}:{x(0, 1)}:{x(0, 1)}", "chromahold": lambda: f"{colour()}:{x(.01, .6)}:{x(0, .5)}",
        "huesaturation": lambda: f"{x(-180, 180)}:{x(-1, 1)}:{x(-1, 1)}:{'+'.join(r.sample('rygcbm', n(1, 6)))}:{x(0, 9)}:{x(0, 1)}:{x(0, 1)}:{x(0.1, 1)}:{n(0, 1)}",
        "selectivecolor": lambda: r.choice(["absolute:", "relative:"]) + ":".join(k + "=" + " ".join(x(-1, 1) for _ in range(4)) for k in r.sample("reds yellows greens cyans blues magentas whites neutrals blacks".split(), n(1, 9))),
        "colorkey": lambda: f"{colour()}:{x(.01, .8)}:{x(0, .5)}", "colorhold": lambda: f"{colour()}:{x(.01, .8)}:{x(0, .5)}", "lumakey": lambda: f"{x(0, 1)}:{x(0, .5)}:{x(0, .5)}",
        "hsvkey": lambda: f"{x(-360, 360)}:{x(-1, 1)}:{x(-1, 1)}:{x(.01, 1)}:{x(0, 1)}", "hsvhold": lambda: f"{x(-360, 360)}:{x(-1, 1)}:{x(-1, 1)}:{x(.01, 1)}:{x(0, 1)}",
        "despill": lambda: f"{n(0, 1)}:{x(0, 1)}:{x(0, 1)}:{x(-3, 3)}:{x(-3, 3)}:{x(-3, 3)}:{x(-2, 2)}:{n(0, 1)}", "monochrome": lambda: f"{x(-1, 1)}:{x(-1, 1)}:{x(.1, 10)}:{x(0, 1)}",
        "chromanr": lambda: f"{x(1, 200)}:{n(1, 6)}:{n(1, 6)}:{n(1, 7)}:{n(1, 7)}:distance={n(0, 1)}", "yaepblur": lambda: f"{n(0, 12)}:{n(0, 15)}:{n(1, 5000)}",
        "edgedetect": lambda: f"{x(.3, 1)}:{x(0, .3)}:mode={r.choice(['wires', 'colormix', 'canny'])}", "maskfun": lambda: f"{n(0, 255)}:{n(0, 255)}:{n(0, 15)}:{n(0, 255)}:{n(0, 255)}",
        "normalize": lambda: f"{colour()}:{colour()}:0:{x(0, 1)}:{x(0, 1)}",
        "delogo": lambda: f"{n(1, 30)}:{n(1, 30)}:{n(1, 30)}:{n(1, 30)}:{n(0, 1)}",
        "stereo3d": lambda: "{}:{}".format(*(r.choice("sbsl sbsr abl abr irl irr icl icr".split()) for _ in range(2))), "lut3d": lambda: f"interp={n(0, 4)}", "alphaextract": lambda: "",
        "rotate": lambda: f"{x(-7, 7)}:{n(9, 90)}:{n(9, 90)}:{colour()}:{n(0, 1)}", "shear": lambda: f"{x(-2, 2)}:{x(-2, 2)}:{colour()}:{n(0, 1)}",
        "lenscorrection": lambda: f"{x(0, 1)}:{x(0, 1)}:{x(-1, 1)}:{x(-1, 1)}:{n(0, 1)}:{colour()}",
        "perspective": lambda: ":".join(f"{a}+{n(-9, 9)}" for a in "0 0 W 0 0 H W H".split()) + f":{n(0, 1)}:{n(0, 1)}", "vignette": lambda: f"{x(0, 1.6)}:w*{x(0, 1)}:h*{x(0, 1)}:{n(0, 1)}:dither=0",
        "deband": lambda: ":".join(x(.01, .5) for _ in range(4)) + f":{n(-20, 20)}:{x(-6, 6)}:{n(0, 1)}", "noise": lambda: f"{n(0, 9999)}:{n(1, 100)}:{r.choice(['p', 'u', 'u+p', ''])}",
        "gradfun": lambda: f"{x(.51, 30)}:{n(4, 32)}", "guided": lambda: f"{n(1, 8)}:{x(.001, 1)}:{n(0, 1)}:{n(2, 9)}:planes={n(0, 15)}", "chromakey": lambda: f"{colour()}:{x(.01, .6)}:{x(0, .5)}",
        "colorspace": lambda: "{}:iall={}:range={}:format={}:wpadapt={}".format(*(r.choice(v.split()) for v in ("bt470m bt470bg bt601-6-525 bt709 smpte240m bt2020",) * 2 + ("tv pc", "yuv420p yuv422p yuv444p", "bradford vonkries identity"))),
        "geq": lambda: "{}:i={}".format(r.choice([f"'{t}'" if fmt[0] != "g" or fmt == "gray" else f"r='{t}':g='{t}+9'" for t in (
            f"p(X+{x(-9, 9)},Y*{x(.3, 2)})", f"p(X,Y)*{x(0, 2)}+X*{x(-1, 1)}", f"p(X+p(X,Y)/{n(9, 99)},Y)", f"if(gt(p(X,Y),p({n(0, 40)},Y)),p(Y,X),p(X,Y)*{x(0, 1)})", f"mod(p(X,Y)*X,{n(2, 300)})",
            f"abs(p(X-{x(0, 3)},Y)-p(X,Y+{x(0, 3)}))*{x(0, 2)}", f"p(X,Y)*gauss((X-W/2)/{n(9, 30)})*{x(1, 3)}")]), n(0, 1)),
        "bilateral": lambda: f"{x(0, 60)}:{x(.001, 1)}:{n(0, 15)}", "dblur": lambda: f"{x(0, 360)}:{x(0, 40)}:{n(0, 15)}",
        "deblock": lambda: f"{n(0, 1)}:{8 * n(1, 3)}:{x(0, 1)}:{x(0, .5)}:{x(0, .5)}:{x(0, .5)}:{n(0, 15)}",
        "bitplanenoise": lambda: f"{n(1, 8)}:1", "pp7": lambda: f"{n(1, 64)}:{n(0, 2)}", "nlmeans": lambda: f"{x(1, 30)}:{n(0, 9)}:{n(0, 9)}:{n(0, 7)}:{n(0, 7)}",
        "vaguedenoiser": lambda: f"{x(.1, 60)}:{n(0, 2)}:{n(1, 6)}:{x(0, 100)}:{n(0, 15)}", "owdenoise": lambda: f"{n(8, 16)}:{x(0, 40)}:{x(0, 40)}",
        "v360": lambda: f"{r.choice(KINDS)}:{r.choice(KINDS)}:{r.choice('near line lagrange9 cubic sp16'.split())}:{n(9, 90)}:{n(9, 70)}:" + ":".join(filter(None, (
            some("yaw pitch roll", lambda: x(-180, 180)), some("h_flip v_flip d_flip ih_flip iv_flip in_trans out_trans in_stereo", lambda: n(0, 1)), some("h_offset v_offset", lambda: x(-1, 1)),
            some("in_pad out_pad", lambda: x(0, .1)), some("fin_pad fout_pad", lambda: n(0, 3)), some("in_frot out_frot", lambda: "".join(r.choices("0123", k=6))),
            some("in_forder out_forder", lambda: "".join(r.sample("rludfb", 6))), some("h_fov v_fov ih_fov iv_fov", lambda: x(10, 300)), r.choice(["", "", "d_fov=" + x(10, 300), "id_fov=" + x(10, 300)]),
            "rorder=" + "".join(r.choices("ypr", k=3))))),
        "median": lambda: "", "hflip": lambda: "", "transpose": lambda: ""}
    for _ in range(int(os.environ.get("FILTERS", "250"))):
        fmt = r.choice(["gray", "yuv420p", "yuv422p", "yuv444p", "yuv440p", "gbrp", "gbrp", "rgb24", "bgr24", "rgba", "bgra", "argb", "gbrap", "yuva420p", "yuva444p"])
        has = [k for k in make if fmt in vision_ffmpeg.vision_ffmpeg_filters.FILTERS.get(k, ([fmt],))[0]]
        text = ",".join("=".join(filter(None, (k, make[k]()))) for k in r.choices(has, k=n(1, 3)))
        if fmt != "rgb24" and "a" not in fmt[:5] and r.random() < .3 or fmt == "gray" and r.random() < .3:
            text = f"split[a][b];[b]{text}[c];[a][c]" + r.choice(["blend=all_mode=" + r.choice(MODES) + ":all_opacity=" + x(0, 1), "maskedthreshold=" + str(n(0, 99)), "hstack", "vstack",
                                                                   f"mix=weights={x(-1, 2)} {x(.2, 2)}:scale={x(0, 1)}", f"limitdiff={x(0, 1)}:{x(0, 5)}", "framepack=" + r.choice(["tab", "sbs", "lines", "columns"]),
                                                                   f"overlay={place()}:{place()}:format={fmt[:-1]}"])
        yield fmt, text, "-filter_complex", "", (n(16, 90), n(16, 70))


# (format, graph, size, the share of pixels that may be off by 1): the filters on spectra. An impulse of one pixel is the worst
# for convolve, which cuts off what is then near a whole number
IMPULSE = "split[a][b];[b]geq=lum='if(eq(X,32)*eq(Y,20),200,0)'[c];[a][c]convolve"
NEAR = [
    ("gray", "fftdnoiz", (64, 40), .05), ("gray", "fftdnoiz=sigma=30:block=8:overlap=0.25", (64, 40), .01),
    ("yuv420p", "fftdnoiz=sigma=20:block=16:method=hard:amount=0.7", (80, 72), .01), ("yuva444p", "fftdnoiz=sigma=15:planes=9", (64, 48), .01),
    ("gbrp", "fftdnoiz=sigma=50:overlap=0.6", (64, 40), .01), ("gray", "fftfilt", (64, 40), .02),
    ("gray", "fftfilt=dc_Y=3:weight_Y='squish((Y+X)/100-1)'", (64, 40), .01), ("yuv420p", "fftfilt=weight_Y='lt(X,20)':weight_U=2", (60, 46), .01),
    ("yuv422p", "fftfilt=weight_Y='1+squish(1-(Y+X)/100)':dc_U=5", (53, 37), .01), ("gray", "split[a][b];[b]avgblur=3[c];[a][c]convolve", (64, 48), .01),
    ("yuv420p", "split[a][b];[b]vflip,avgblur=2[c];[a][c]convolve=planes=1:noise=0.1", (64, 48), .01),
    ("gbrp", "split[a][b];[b]negate[c];[a][c]convolve=planes=5", (32, 32), .01), ("gray", IMPULSE, (64, 40), .4),
    ("gray", "split[a][b];[b]crop=40:32,hflip[c];[a][c]xcorrelate", (64, 48), .01), ("gray", "split[a][b];[b]crop=16:12:20:30[c];[a][c]xcorrelate", (100, 75), .01),
    ("yuv420p", "split[a][b];[b]crop=64:48:10:20[c];[a][c]xcorrelate", (128, 96), .01)]


def command(fmt, w, h, graph, option="-vf", after=""):
    out = ["-map", "[out]"] if graph.endswith("[out]") else []
    # with several threads these two read rows of another width than the frame's, if the filter makes a new frame (6.1.1)
    # and chromakey starts anew behind the edge in each part,
    # and pseudocolor starts at a row of the other plane that is none of its own, unless the threads' parts are even
    out += ["-filter_threads", "1", "-filter_complex_threads", "1"] if re.search("vibrance|colorlevels|pseudocolor|chromakey", graph) else []
    graph = [option, graph] if graph else []
    return ["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", fmt, "-s", f"{w}x{h}", "-i", "-", *graph, *out, *after.split(), "-f", "rawvideo", "-"]


def commands():
    like = vision_ffmpeg.probe(FFMPEG)
    have = subprocess.run([FFMPEG, "-hide_banner", "-filters"], capture_output=True, text=True).stdout.split()
    cases = [(f, c, "-vf", "", (53, 67)) for f, c in COMMANDS] + [(f, c, "-filter_complex", "", (53, 67)) for f, c in GRAPHS]
    cases += [(f, c, "-vf", after, (53, 67)) for f, c, after in SCALES]
    # an image of two rows on the way: the second thread needs all of them at once
    cases.append(("bgr24", "scale=15:-1:flags=sinc+full_chroma_int,scale=27:-1:flags=spline,format=yuv444p,scale=iw:70:flags=sinc,format=yuv420p", "-vf", "", (62, 10)))
    # what the native code once had wrong: a row that another stage of the same row still needed, and a table read at what a table has
    cases.append(("gray", "pixelize=9:6:max,removegrain=2", "-vf", "", (44, 32)))
    cases.append(("yuv444p", "split[a][b];[b]chromahold=red:.3:.1[c];[a][c]blend=all_mode=phoenix:all_opacity=.4", "-filter_complex", "", (40, 30)))
    # a table of a float between 0 and 1
    cases.append(("rgb24", "colorchannelmixer=rr=1.836:rb=1.284:gr=1.662:gb=-0.688:br=-0.968:bb=1.192,colorbalance=bs=0.749:rm=-0.182:rh=-0.085,"
                  "colorlevels=bimin=0.261:romin=0.338:gimax=0.774", "-vf", "", (39, 45)))
    # one row of colours has the shape of a plane of 3 or 4 columns: the generated code once took it for that
    cases += [(f, c, "-vf", "", (40, 1)) for f, c in (("rgb24", "negate"), ("rgb24", "histeq"), ("rgba", "hflip"), ("bgr24", "datascope=s=40x1"))]
    # pixscope: a frame of 640x480 and more, the scope in the middle, at the edges and under its window
    cases += [(f, "pixscope" + o, "-vf", "", s) for f, o, s in (
        ("yuv420p", "", (640, 480)), ("yuv420p", "=x=0:y=0:w=80:h=80:o=1", (641, 481)), ("yuv420p", "=x=1:y=1:wx=.5:wy=1:w=1:h=3", (650, 490)),
        ("yuv422p", "=x=.3:y=.7:w=13:h=5:o=0", (643, 483)), ("yuv444p", "=x=.9:y=.1:w=14:h=20:o=.8", (640, 480)),
        ("yuv440p", "=x=.11:w=9:h=9:wx=.333", (645, 481)), ("gray", "=w=3:h=2", (640, 480)), ("gbrp", "=x=.7:y=.4", (641, 480)),
        ("rgb24", "=x=.2:w=8", (640, 480)), ("bgr0", "=y=.8", (640, 480)), ("rgba", "=x=.6:y=.6:w=11:h=11", (640, 481)),
        ("argb", "=wx=0:wy=0", (642, 480)), ("yuva420p", "=x=.25:y=.25:wx=.25:wy=.25", (640, 480)), ("gbrap", "=w=33:h=40", (640, 480)))]
    # one pixel: all operands of an addition had one element, and the result the shape of the number. A waveform of rows that have
    # at most one or two pixels of a value: a count that its range did not say, and no model had a cast from it
    cases += [("gray", "negate", "-vf", "", (1, 1)), ("rgb24", "negate", "-vf", "", (1, 1)), ("gray", "waveform", "-vf", "", (40, 1)), ("gray", "waveform=display=overlay", "-vf", "", (40, 2))]
    # pp's deinterlacers: at heights of 6 or 7 past a multiple of 8 the library reads lines left over from the block before
    cases += [(f, f"pp={k}", "-vf", "", size) for k in ("li", "md", "fd", "lb", "l5", "ci") for f, size in (
        ("gray", (33, 16)), ("gray", (24, 22)), ("yuv420p", (48, 30)), ("yuv422p", (48, 23)), ("yuv440p", (19, 38)), ("gbrp", (27, 31)), ("yuv444p", (48, 68)))]
    cases += [("yuv420p", c, "-vf", "", (48, 46)) for c in ("pp=subfilters=linblenddeint|y", "pp=fd|n", "pp=li|nochrom/-li/md|c", "pp=-ci")]
    cases += [("yuv420p", f"removelogo={path}", "-vf", "", size) for size, path in logo_masks(tempfile.mkdtemp())]
    cases += [("gbrpf32le", c, "-vf", "", (53, 67)) for c in FLOAT]
    cases += [(f, c, "-filter_complex", "-frames:v 1", (16, 16)) for f, c in SOURCED] + [(f, c, "-filter_complex", "", (48, 40)) for f, c in MIXED]
    cases += [(f, c, "-vf", "", SIZE) for f, c in WRITTEN + WARPED] + [(f, c, "-filter_complex", "", SIZE) for f, c in BRANCHES]
    cases += [(f, c, "-filter_complex", "", (256, 256)) for f, c in PAIRS] + [(f, c, "-vf", "", (200, 150)) for f, c in FEW]
    maybe = list(random_scales(random.Random(int(os.environ.get("SEED", "4")))))
    maybe += random_filters(random.Random(int(os.environ.get("SEED", "4"))))
    cases += maybe
    left = [c for c in cases if any(f[0] not in have for chain in vision_ffmpeg_text.parse_graph(c[1]) for f in chain)]
    if left:
        print(f"{len(left)} commands have filters that this ffmpeg was built without")

    only = os.environ.get("ONLY")
    cases = [c for c in cases if c not in left and (not only or re.search(only, c[1]))]

    def one(case):
        try:
            return case, against(case)
        except Exception as e:  # so that one run tells of all the cases
            return case, f"{type(e).__name__}: {e}"

    def against(case):
        fmt, graph, option, after, (w, h) = case
        cmd = command(fmt, w, h, graph, option, after)
        try:
            model = vision_ffmpeg.to_model(cmd, like=like)
            custom = vision_ffmpeg.to_model(cmd, like=like, custom=True)
        except ValueError as e:
            return None if case in maybe else str(e)
        rng = np.random.default_rng(w * h)
        if fmt == "gbrpf32le":  # the bits, which a comparison of numbers would not see in NaNs and zeros
            x = floats(rng, h, w)
            run = subprocess.run([FFMPEG, *cmd[1:]], input=b"".join(p.tobytes() for p in x), capture_output=True)
            got = [by_ort(model, x), by_code(model, x), by_ort(custom, x)]
            if run.returncode or not standard(model) or any(b"".join(p.tobytes() for p in g) != run.stdout for g in got):
                return f"ffmpeg, ONNX Runtime and the code differ: {run.stderr[-200:]}"
            return ""
        x = [rng.integers(0, 256, s, dtype=np.uint8) for s in vision_ffmpeg.Frame(fmt, w, h).shape()]
        x = x if any(i.name.startswith("x") for i in model.graph.input) else []  # sources alone read no video
        if (h, w) == (256, 256):
            x = [np.tile(np.arange(256, dtype=np.uint8), (256, 1))] * len(x)
        if (fmt, graph) in FEW:  # nine colours, of which some are near others
            level = np.array([[20, 90, 200, 7], [24, 93, 196, 7], [230, 200, 40, 9], [20, 90, 200, 8], [130, 120, 110, 7], [140, 128, 100, 7], [0, 0, 0, 0], [255, 255, 255, 255], [128, 122, 114, 7]], np.uint8)
            x = [level[np.where(rng.random((h, w)) < .7, 0, rng.integers(0, 9, (h, w)))]]
            x[0][h // 2:] = level[rng.integers(0, 9, (h - h // 2, w))]
        if w % 2 and case in maybe:  # the greatest differences between neighbours
            x = [np.where(p < 128, 0, 255).astype(np.uint8) for p in x]
        run = subprocess.run([FFMPEG, *cmd[1:]], input=b"".join(p.tobytes() for p in x), capture_output=True)
        x += [p for frames in vision_ffmpeg.drawn(model) for p in next(frames)]  # the models of moving sources read their frames too
        want, got = np.frombuffer(run.stdout, np.uint8), by_ort(model, x)
        flat = np.concatenate([g.ravel() for g in got])
        if run.returncode or not np.array_equal(flat, want):
            return f"{flat.size} pixels against {want.size}, {run.stderr[-200:]}"
        return "" if standard(model) and same(by_code(model, x), got) and same(by_ort(custom, x), got) else "code, or custom operators"
    def moving(case):
        graph, frames = case
        try:
            cmd = command("gray", 16, 16, graph + "[out]", "-filter_complex", f"-frames:v {frames}")
            model = vision_ffmpeg.to_model(cmd, like=like)
            custom = vision_ffmpeg.to_model(cmd, like=like, custom=True)
            run = subprocess.run([FFMPEG, *cmd[1:]], input=bytes(256), capture_output=True)
            out, sources = b"", vision_ffmpeg.drawn(model)
            for k in range(frames):
                x = [p for source in sources for p in next(source)]
                got = by_ort(model, x)
                if k in (0, frames - 1) and not (same(by_code(model, x), got) and same(by_ort(custom, x), got)):
                    return case, f"code, or custom operators, at frame {k}"
                out += b"".join(g.tobytes() for g in got)
            return case, "" if not run.returncode and out == run.stdout and standard(model) else f"{len(out)} bytes against {len(run.stdout)}, {run.stderr[-200:]}"
        except Exception as e:
            return case, f"{type(e).__name__}: {e}"

    # The filters of scripts/vision_filters_freq.py, whose Fourier transforms are not av_tx's: within 1 of ffmpeg, on pictures of
    # noise and of waves; the compiled code and the custom operators make what ONNX Runtime makes of the model, to the bit
    def near(case):
        fmt, graph, (w, h), most = case
        try:
            cmd = command(fmt, w, h, graph, "-filter_complex" if "[" in graph else "-vf")
            model = vision_ffmpeg.to_model(cmd, like=like)
            custom = vision_ffmpeg.to_model(cmd, like=like, custom=True)
            rng = np.random.default_rng(w * h)
            shapes = vision_ffmpeg.Frame(fmt, w, h).shape()
            waves = [np.clip(128 + 100 * np.sin(np.arange(s[1]) / 7) * np.cos(np.arange(s[0]) / 5)[:, None] + rng.integers(-8, 9, s), 0, 255).astype(np.uint8) for s in shapes]
            for x in ([rng.integers(0, 256, s, dtype=np.uint8) for s in shapes], waves):
                run = subprocess.run([FFMPEG, *cmd[1:]], input=b"".join(p.tobytes() for p in x), capture_output=True)
                got = by_ort(model, x)
                flat, want = np.concatenate([g.ravel() for g in got]), np.frombuffer(run.stdout, np.uint8)
                if run.returncode or flat.size != want.size:
                    return case, f"{flat.size} pixels against {want.size}, {run.stderr[-200:]}"
                off = np.abs(flat.astype(int) - want.astype(int))
                if off.max() > 1 or (off > 0).mean() > most:
                    return case, f"off by up to {off.max()}, {(off > 0).mean():.4f} of the pixels"
                if not (standard(model) and same(by_code(model, x), got) and same(by_ort(custom, x), got)):
                    return case, "code, or custom operators"
            return case, ""
        except Exception as e:
            return case, f"{type(e).__name__}: {e}"

    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for (graph, frames), why in pool.map(moving, [c for c in MOVING if c[0].split("=")[0].split(",")[0] in have and (not only or re.search(only, c[0]))]):
            expect(f"{graph}, {frames} frames", not why, why)
        for (fmt, graph, size, _), why in pool.map(near, [c for c in NEAR if all(f[0] in have for chain in vision_ffmpeg_text.parse_graph(c[1]) for f in chain)
                                                          and (not only or re.search(only, c[1]))]):
            expect(f"{fmt} {size} {graph}, within 1", not why, why)
        no = 0
        for (fmt, graph, _, after, size), why in pool.map(one, cases):
            if why is None:
                no += 1
            else:
                expect(f"{fmt} {size} {graph} {after}", not why, why)
    print(f"{no} of {len(maybe)} random chains have no model")

    for text in ("crop=10:10:n:0", "pp", "pp=hb", "pp=li/md", "pp=fd|x", "crop=100:10", "format=yuv420p|yuv444p", "scale=20:20:interl=1", "scale=20:20:eval=frame",
                 "scale=20:20:flags=fast_bilinear", "scale=20:20:flags=area+bilinear", "scale=n+20:20", "scale=20:20:in_v_chr_pos=0", "scale=0-0/0:20", "scale=20*dar:20",
                 "format=rgb24,limiter=9", "format=nv12", "noformat=gray|yuv420p", "scale=out_color_matrix=bt709,format=yuv444p", "format=yuv420p,scale=in_color_matrix=bt601:out_color_matrix=bt709", "negate=enable='gt(t,3)'",
                 "transpose=1:passthrough=portrait", "split[a][b];[a][b]blend=all_mode=interpolate", "sobel=delta=-1", "eq=contrast=t", "median=2", "drawbox=w=t*10", "split[a][b];[b]transpose[c];[a][c]hstack", "format=yuv420p,format=yuva420p,split[a][b];[a][b]hstack", "format=yuv420p,format=yuva420p,split[a][b];[a][b]vstack", "boxblur=99", "shufflepixels", "shufflepixels=2:s=1", "shufflepixels=1:h=5:s=1", "pseudocolor=preset=viridis", "pseudocolor=i=1", "lut1d=none.cube", "format=yuv420p,setfield=tff,fieldorder=bff", "curves=vintage", "split[a][b];[a][b]blend=all_expr=X", "scroll=h=0.1", "swaprect=30:30:0:0:9:9", "swaprect=x1=n",
                 "huesaturation", "split[a][b];[a][b]mix=weights=1 -1", "split[a][b];[a][b]framepack=frameseq", "split=3[a][b][c];[a][b][c]maskedclamp=300", "format=yuv422p,split[a][b];[a][b]premultiply", "removegrain=25", "format=rgb24,selectivecolor=reds=2",
                 "pixscope", "scale=700:500,pixscope=x=1:y=1:w=50", "datascope=s=5000x20", "datascope=s=12x8:axis=1", "datascope=s=0x20", "datascope=mode=3", "pad=20:20", "split[a][b];[a][b]overlay=format=rgb", "split[a][b];[a]hflip", "[a]negate[a]", "overlay", "lut=c0=random(0)", "lut=c0=2k", "lut=c0=val+", "hflip=1", "crop=c=3",
                 "convolution=0m='1 2 1':0mode=row", "convolution=0m='-1 0 0 0 0 0 0 0 0'", "lutyuv=y=val", "lut=c0=st(0\\,1)",
                 "format=rgb24,colorkey", "alphaextract", "alphamerge", "split[a][b];[a][b]alphamerge", "format=bgra,format=yuva420p", "format=bgra,scale=20:20", "format=bgra,format=gbrap", "hqx=5",
                 "format=bgra,hqx=5", "delogo", "delogo=0:5:9:9", "delogo=9:9:44:9", "delogo=t:5:9:9", "setsar=2,delogo=9:9:9:9", "edgedetect=low=.5:high=.4", "stereo3d", "format=rgb24,stereo3d", "format=yuv444p,stereo3d=sbsl:abl",
                 "stereo3d=abl:al", "stereo3d=irl:chl", "stereo3d=sbsl:hdmi", "format=rgb24,lut3d=none.cube", "format=rgb24,lut3d=curve.cube", "format=yuv420p,yaepblur=30", "format=yuv444p,chromanr=sizew=90:sizeh=90",
                 "format=yuv444p,chromanr=threy=9", "rotate=t", "rotate=.1:c=none", "rotate=.1:ow=0", "shear=.1:c=none", "shear=3", "perspective=0:0:9:9:9:9:9:9",                  "perspective=0:0:W:0:0:H:W/4:H/4", "perspective=eval=frame", "displace", "vignette", "vignette=dither=0:eval=frame", "vignette=dither=0:aspect=2", "deband=c=1", "noise=alls=9:allf=t", "noise=alls=101", "gradfun=60", "guided=eps=0", "guided=9",
                 "format=yuv444p,chromakey", "format=yuv444p,colorspace=bt709", "format=yuv444p,colorspace=all=bt709:iall=bt709:dither=fsb", "format=yuv420p,colorspace=all=bt709:iall=bt2020", "colorspace=all=bt709:iall=bt2020",
                 "geq", "geq=r=1", "geq=T", "geq=lum=9:r=9", "geq='sin(p(X,Y)*X)'", "geq='p(X,Y)/(p(X+1,Y)-9)'", "geq='sqrt(p(X,Y)-p(X+1,Y))'", "geq='lumsum(X,Y)'", "geq='pow(p(X,Y),X)'", "geq='p(0/0,Y)'", "geq=9:i=cubic",
                 "format=rgb24,geq=r=1", "format=rgb24,split[a][b];[a][b]haldclut", "scale2ref", "deblock=block=4", "crop=49:40,deblock", "bilateral=sigmaR=0", "format=rgb24,bilateral", "format=rgb24,dblur",
                 "bitplanenoise", "bitplanenoise=1:1,crop=1:1,bitplanenoise=1:1", "pp7", "crop=7:9,pp7=5", "crop=9:9,nlmeans=r=19", "nlmeans=r=19", "vaguedenoiser=type=bayes", "vaguedenoiser=0", "crop=4:4,vaguedenoiser",
                 "owdenoise", "format=yuv420p,owdenoise=cs=0", "fftdnoiz=block=24", "fftdnoiz=prev=1", "fftdnoiz=window=hamming", "crop=36:40,fftdnoiz", "fftfilt=eval=frame", "fftfilt=weight_Y=N", "fftfilt=weight_Y='weight_Y(X,Y)'", "split[a][b];[a][b]convolve", "crop=64:48,split[a][b];[a][b]convolve=impulse=first", "split[a][b];[a][b]xcorrelate", "split[a][b];[a][b]deconvolve", "spp=3", "bm3d", "uspp", "format=rgb24,dctdnoiz=overlap=3", "format=rgb24,dctdnoiz=n=4", "format=rgb24,dctdnoiz=e=1", "dctdnoiz", "hqdn3d=1:2:3:4:5", "split[a][b];[a][b]morpho", "crop=1:9,split[a][b];[a][b]varblur", "split[a][b];[b]crop=3:3[c];[a][c]morpho=structure=first", "split[a][b];[b]crop=12:11[c];[a][c]morpho", "v360=e:eac", "v360=tetrahedron:e", "v360=out_stereo=sbs", "v360=alpha_mask=1", "v360=interp=lanczos", "v360=w=20", "v360=in_forder=rrudfb"):
        refused(f"the filters {text}", lambda t=text: vision_ffmpeg.to_model(command("gray", 53, 67, t)))
    for fmt, text in (("gray", "exposure"), ("gbrp", "split[a][b];[a][b]multiply"), ("gbrp", "tonemap"), ("gbrpf32le", "negate"), ("gbrpf32le", "hflip"), ("gbrpf32le", "format=gbrp"), ("gbrp", "format=gbrpf32le"),
                      ("gbrpf32le", "scale=20:20"), ("gbrpf32le", "tonemap=gamma"), ("gbrpf32le", "setparams=colorspace=bt709,tonemap"), ("gbrpf32le", "colorchannelmixer=pc=lum")):
        refused(f"{fmt}: {text}", lambda f=fmt, t=text: vision_ffmpeg.to_model(command(f, 53, 67, t)))
    for text in ("nullsrc,format=gray[out]", "mandelbrot,format=gray[out]", "testsrc2[out]", "testsrc2,format=nv12[out]", "cellauto=s=8x8,format=gray[out]", "life=s=8x8,format=gray[out]",
                 "life=s=8x8:seed=1:mold=3,format=gray[out]", "sierpinski,format=rgb24[out]", "gradients=c0=red:c1=blue[out]", "gradients=seed=1[out]", "testsrc,tmix[out]", "testsrc,fade=in:0:5[out]",
                 "testsrc=s=48x40,format=yuv420p[c];[0:v][c]overlay[out]", "testsrc=s=48x40:r=30,format=yuv420p[c];[0:v][c]overlay=shortest=1[out]",
                 "[0:v]tmix[t];testsrc=s=48x40,format=yuv420p[c];[t][c]overlay=shortest=1[out]", "color[out]", "color,format=gray,fade=in:0:5[out]", "zoneplate=kt=1,format=yuv444p[out]",
                 "color=s=20x20,format=yuv420p[c];[0:v][c]overlay[out]", "color=s=20x20:r=30,format=yuv420p[c];[0:v][c]overlay=shortest=1[out]",
                 "color=s=20x20:d=1,format=yuv420p[c];[0:v][c]overlay=shortest=1[out]", "[0:v]tmix[t];color=s=20x20,format=yuv420p[c];[t][c]overlay=shortest=1[out]"):
        refused(f"the graph {text}", lambda t=text: vision_ffmpeg.to_model(command("yuv420p", 48, 40, t, "-filter_complex")))
    refused("transpose of 4:2:2", lambda: vision_ffmpeg.to_model(command("yuv422p", 53, 67, "transpose")))
    for text in ("ffmpeg -i a.mp4 -vf format=gray,negate b.mp4", "ffmpeg -s 9x9 -i a -vf negate b", "ffmpeg -s 9x9 -pix_fmt gray -i a -s 0x3 b",
                 "ffmpeg -s 9x9 -pix_fmt gray -i a -vf negate -pix_fmt nv12 b", "ffmpeg -s 9x9 -color_range pc -pix_fmt yuv420p -i a -s 3x3 b",
                 "ffmpeg -s 9x9 -pix_fmt gray -i a -filter_complex scale=20:20 -sws_flags area b", "ffmpeg -s 9x9 -pix_fmt gray -i a -i c b", "ffmpeg -s 9x9 -pix_fmt gray -i a b c",
                 "ffmpeg -s 9x9 -pix_fmt gray -i a -sws_flags fast_bilinear -s 20x20 b"):
        refused(text, lambda t=text: vision_ffmpeg.to_model(t))
    m = vision_ffmpeg.to_model("ffmpeg -y -i in.mp4 -an -filter:v 'format=gray, negate' -c:v libx264 -crf 20 out.mp4", (40, 30))
    x = check.rng.integers(0, 256, (30, 40), dtype=np.uint8)
    expect("a command without the size", same(by_ort(m, [x]), [255 - x]))
    m = vision_ffmpeg.to_model("ffmpeg -f lavfi -i testsrc2=s=40x30:r=5 -vf format=gray,negate out.mp4")
    expect("the size of a source", same(by_ort(m, [x]), [255 - x]))


# --- OpenCV

def functions():
    k5 = np.ones((5, 5), np.uint8)
    sharp = np.array([[0, -1, 0], [-1, 5, -1], [0, -1, 0]], dtype=np.float32)
    table = np.random.default_rng(3).integers(0, 256, 256, dtype=np.uint8)
    one = {
        "threshold": lambda cv, a: cv.threshold(a, 99.0, 255, cv.THRESH_BINARY)[1],
        "threshold between": lambda cv, a: cv.threshold(a, 99.5, 200, cv.THRESH_BINARY_INV)[1],
        "LUT": lambda cv, a: cv.LUT(a, table), "flip": lambda cv, a: cv.flip(a, -1), "not": lambda cv, a: ~a,
        "rotate": lambda cv, a: cv.rotate(a, cv.ROTATE_90_CLOCKWISE), "rotate left": lambda cv, a: cv.rotate(a, cv.ROTATE_90_COUNTERCLOCKWISE),
        "rotate half": lambda cv, a: cv.rotate(a, cv.ROTATE_180), "T": lambda cv, a: a.T, "cut": lambda cv, a: a[3:40, ::-1][::-1, 5:-4],
        "border": lambda cv, a: cv.copyMakeBorder(a, 1, 2, 3, 4, cv.BORDER_REFLECT_101), "gaussian": lambda cv, a: cv.GaussianBlur(a, (3, 3), 0),
        "blur": lambda cv, a: cv.blur(a, (5, 5)), "box": lambda cv, a: cv.boxFilter(a, -1, (3, 3)),
        "sharpen": lambda cv, a: cv.filter2D(a, -1, sharp), "filter2D": lambda cv, a: cv.filter2D(a, -1, sharp / 4),
        "erode": lambda cv, a: cv.erode(a, None), "dilate": lambda cv, a: cv.dilate(a, k5, iterations=2),
        "add 40": lambda cv, a: cv.add(a, 40), "subtract from 200": lambda cv, a: cv.subtract(200, a), "absdiff 90": lambda cv, a: cv.absdiff(a, 90),
        "and 240": lambda cv, a: cv.bitwise_and(a, 240), "min 77": lambda cv, a: cv.min(a, 77), "max 77": lambda cv, a: cv.max(77, a),
        "unsharp": lambda cv, a: cv.add(a, cv.subtract(a, cv.GaussianBlur(a, (5, 5), 0))),
        "two outputs": lambda cv, a: (cv.erode(a, None), cv.dilate(cv.blur(a, (3, 3)), None)),
        "one twice": lambda cv, a: (cv.erode(a, None),) * 2, "nothing": lambda cv, a: a,
        "document": lambda cv, a: cv.threshold(cv.absdiff(cv.dilate(a, k5), cv.GaussianBlur(a, (5, 5), 0)), 30, 255, cv.THRESH_BINARY_INV)[1],
        "stage of a stage": lambda cv, a: cv.max(cv.flip(cv.blur(a, (7, 7)), 0), cv.transpose(cv.erode(cv.transpose(a), k5))),
    }
    for op in ("ERODE", "DILATE", "OPEN", "CLOSE", "GRADIENT", "TOPHAT", "BLACKHAT"):
        one[op] = lambda cv, a, op=op: cv.morphologyEx(a, getattr(cv, "MORPH_" + op), cv.getStructuringElement(cv.MORPH_RECT, (3, 3)), iterations=2)
    two = {n: lambda cv, a, b, n=n: getattr(cv, n)(a, b) for n in ("add", "subtract", "absdiff", "max", "min", "bitwise_and", "bitwise_or", "bitwise_xor")}
    two["motion"] = lambda cv, a, b: cv.dilate(cv.threshold(cv.absdiff(cv.GaussianBlur(a, (5, 5), 0), cv.GaussianBlur(b, (5, 5), 0)), 25, 255, cv.THRESH_BINARY)[1], None)
    return one, two


def colour_functions():
    """Functions of an image of three channels."""
    def skin(cv, a):
        return cv.morphologyEx(cv.inRange(cv.cvtColor(a, cv.COLOR_BGR2HSV), (0, 40, 60), (25, 180, 255)), cv.MORPH_OPEN, None)

    def luma(cv, a):
        y, cr, cb = cv.split(cv.cvtColor(a, cv.COLOR_BGR2YCrCb))
        return cv.cvtColor(cv.merge([cv.GaussianBlur(y, (5, 5), 0), cr, cb]), cv.COLOR_YCrCb2BGR)
    out = {
        "nothing": lambda cv, a: a, "blur": lambda cv, a: cv.GaussianBlur(a, (5, 5), 0), "a channel": lambda cv, a: a[..., 1], "a part of one": lambda cv, a: a[3:40, 5:, 2],
        "cut": lambda cv, a: a[3:40, ::-1], "T": lambda cv, a: cv.transpose(a), "erode": lambda cv, a: cv.erode(~a, None),
        "threshold": lambda cv, a: cv.threshold(a, 99, 255, cv.THRESH_BINARY)[1], "border": lambda cv, a: cv.copyMakeBorder(a, 1, 2, 3, 4, cv.BORDER_REFLECT_101),
        "max": lambda cv, a: cv.max(a, cv.blur(a, (3, 3))), "subtract": lambda cv, a: cv.subtract(a, cv.flip(a, 1)), "grey": lambda cv, a: cv.cvtColor(cv.cvtColor(a, cv.COLOR_BGR2GRAY), cv.COLOR_GRAY2BGR),
        "skin": skin, "luma": luma, "grey and small": lambda cv, a: cv.resize(cv.cvtColor(a, cv.COLOR_BGR2GRAY), (24, 31)),
        "thumbnail": lambda cv, a: cv.cvtColor(cv.resize(cv.GaussianBlur(a, (3, 3), 0), (26, 33), interpolation=cv.INTER_AREA), cv.COLOR_BGR2RGB) if a.shape[0] == 66 else a,
        "in range": lambda cv, a: cv.inRange(a, (10, 20, 30), (200, 255, 99)), "a colour and its grey": lambda cv, a: (cv.flip(a, 0), cv.cvtColor(a, cv.COLOR_RGB2GRAY))}
    out |= {k: lambda cv, a, k=k: cv.cvtColor(a, getattr(cv, "COLOR_" + k)) for k in vision_cv._COLOURS if not k.startswith("GRAY")}
    return out


def resizing(r):
    """[name, function, images]: every interpolation, up and down, by whole and other factors."""
    def f(size, kind):
        return lambda cv, a: cv.resize(a, size, interpolation=getattr(cv, kind))
    for i in range(int(os.environ.get("SIZES", "60"))):
        kind = list(vision_cv._INTER.values())[i % 7]
        if kind in ("INTER_CUBIC", "INTER_LANCZOS4"):
            continue
        h, w, dh, dw = (r.choice([1, 2, 7, 16, 33, 64, 65, 90, 200]) if r.random() < .5 else r.randint(2, 200) for _ in range(4))
        if kind == "INTER_AREA" and (h > dh or w > dw) or r.random() < .2:
            h, w = dh * r.randint(1, 5), dw * r.randint(1, 5)
        x = np.random.default_rng(i).integers(0, 256, (h, w, 3) if i % 3 == 0 and min(h, dh) > 1 else (h, w), dtype=np.uint8)
        yield f"{kind} {x.shape} to {dw}x{dh}", f((dw, dh), kind), [x]


def opencv():
    import cv2
    one, two = functions()
    a = check.images(67, 53)[0]
    every = np.tile(np.arange(256, dtype=np.uint8), (256, 1))  # with its transpose, all pairs

    def run(case):
        name, both, images = case
        f = functools.partial(both, vision_cv)
        want = both(cv2, *images)
        want = list(want) if isinstance(want, tuple) else [want]
        shapes = [i.shape for i in images]
        model = vision_cv.trace(f, *shapes)
        ok = standard(model) and same(by_ort(model, images), want)
        try:
            code = same(by_code(model, images), want)
        except ValueError as e:
            name, code = f"{name}: {e}", False
        return name, ok, same(by_ort(vision_cv.trace(f, *shapes, custom=True), images), want), code
    cases = [(n, f, [a]) for n, f in one.items()] + [(n, f, [every, every.T.copy()]) for n, f in two.items()]
    b = np.random.default_rng(8).integers(0, 256, (66, 52, 3), dtype=np.uint8)
    cases += [(f"{n} of colours", f, [b]) for n, f in colour_functions().items()] + list(resizing(random.Random(6)))
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for name, *oks in pool.map(run, cases):
            for how, ok in zip(("lowered", "custom", "code"), oks):
                expect(f"cv2 {name} ({how})", ok)

    level = np.arange(256, dtype=np.uint8)
    colours = np.stack(np.meshgrid(level, level, level, indexing="ij"), -1).reshape(4096, 4096, 3)
    for k in vision_cv._COLOURS:
        if not k.startswith("GRAY"):
            f = lambda cv, a, k=k: cv.cvtColor(a, getattr(cv, "COLOR_" + k))  # noqa: E731
            expect(f"{k} of all colours", np.array_equal(vision_cv.jit(functools.partial(f, vision_cv))(colours), f(cv2, colours)))

    fast = vision_cv.jit(functools.partial(one["document"], vision_cv), 3)
    for x in (a, a[:40], a):
        expect("jit", np.array_equal(fast(x), one["document"](cv2, x)))
    size = (40, 40)
    for name, f in {
        "a kernel that is no square": lambda v: vision_cv.blur(v, (3, 5)), "a sigma": lambda v: vision_cv.GaussianBlur(v, (5, 5), 1.5),
        "a size without a form": lambda v: vision_cv.GaussianBlur(v, (9, 9), 0), "thirds": lambda v: vision_cv.filter2D(v, -1, np.ones((3, 3)) / 9),
        "a step": lambda v: v[::2], "a cross": lambda v: vision_cv.erode(v, np.array([[0, 1, 0], [1, 1, 1], [0, 1, 0]])),
        "sizes": lambda v: vision_cv.add(v, v[:9]), "pixels": lambda v: np.sum(v), "a constant border": lambda v: vision_cv.copyMakeBorder(v, 1, 1, 1, 1, 0),
        "a fraction": lambda v: vision_cv.add(v, 0.5), "cubic": lambda v: vision_cv.resize(v, (20, 20), interpolation=vision_cv.INTER_CUBIC),
        "area of broken factors": lambda v: vision_cv.resize(v, (30, 30), interpolation=vision_cv.INTER_AREA), "colours of grey": lambda v: vision_cv.cvtColor(v, 6),
        "broken sizes": lambda v: vision_cv.resize(v, None, fx=0.33, fy=0.33), "two channels": lambda v: vision_cv.merge([v, v])}.items():
        refused(name, lambda f=f: vision_cv.trace(f, size))
    refused("a number and colours", lambda: vision_cv.trace(lambda v: vision_cv.add(v, 9), (40, 40, 3)))
    refused("two channels in", lambda: vision_cv.trace(lambda v: v, (40, 40, 2)))


# --- The generated code

BASE = ["-fopenmp", "-fsanitize=undefined", "-fno-sanitize-recover=all"]
BUILDS = {"this machine": None, "AVX2": ["-O2", "-mavx2", "-fopenmp"], "x86-64": ["-O1", *BASE]}


def chain(r, h, w):
    """Filters in a row that fit, and give their size on the way."""
    out = []
    for _ in range(r.randint(1, 6)):
        k = r.randrange(12)
        if k == 0 and min(h, w) > 6:
            y, x = r.randrange(3), r.randrange(3)
            h, w = h - y - r.randrange(3), w - x - r.randrange(3)
            out.append(f"crop {y} {x} {h} {w}")
        elif k == 1:
            t, b, a, c = (r.randrange(4) for _ in range(4))
            if min(h, w) > 4:
                out.append(f"border {r.choice(['reflect101', 'reflect', 'replicate', 'wrap'])} {t} {b} {a} {c}")
                h, w = h + t + b, w + a + c
        elif k == 2:
            out.append("transpose")
            h, w = w, h
        elif k == 3:
            out.append("table " + " ".join(str(r.randrange(256)) for _ in range(256)))
        elif k == 4 and min(h, w) > 4:
            m = [r.randint(-9, 9) for _ in range(9)]
            out.append(f"cv.filter2d 1 {2 ** r.randrange(6)} " + " ".join(map(str, m)))
        elif min(h, w) > 8:
            out.append(r.choice(["negate", "hflip", "vflip", "cv.gaussian 3", "cv.gaussian 5", f"cv.blur {r.randint(1, 3)}", "ff.erosion", "ff.dilation",
                                 f"cv.erode {r.randint(1, 3)}", f"cv.dilate {r.randint(1, 3)}", "threshold tozero 90 0"]))
    return out


def code():
    r = random.Random(11)
    x = np.stack(check.images(67, 50))
    cases = [(f, check.images(67, 50)) for f in [["cv.gaussian 5"] * 4, ["vflip", "cv.blur 3", "vflip", "cv.erode 2"], ["cv.blur 1", "border wrap 3 3 3 3"]]]
    cases += [([ours] if isinstance(ours, str) else ours, list(x)) for ours, _ in check.cv_cases(x[0])]
    cases += [(ours, list(x)) for _, ours, _ in check.ffmpeg_cases(67, 50)]
    for _ in range(int(os.environ.get("CHAINS", "90"))):
        h, w = r.choice([(1, 1), (9, 200), (40, 17), (67, 50), (130, 33), (11, 11)])
        cases.append((chain(r, h, w), check.images(h, w)))

    def run(case):
        i, (filters, images) = case
        try:
            model = vision_onnx.build(images[0].shape, filters)
        except ValueError as e:  # a random kernel without an exact QLinearConv, or an image that got too small
            return filters, None, str(e)
        how = list(BUILDS)[i % len(BUILDS)] if os.uname().machine == "x86_64" else "this machine"
        try:
            f = vision_host.load(model, i % 5 + 1, BUILDS[how])
        except ValueError as e:
            return filters, False, str(e)
        return filters, all(np.array_equal(f(x), by_ort(model, [x])[0]) for x in images), how
    skipped = 0
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for filters, ok, how in pool.map(run, enumerate(cases)):
            if ok is None:
                skipped += 1
            else:
                expect(f"code ({how}) {[f[:40] for f in filters]}", ok, how)
    print(f"{skipped} of {len(cases)} chains have no model")

    # The rows that are written in parts for nfcc (__EDG__), by any C compiler. pp7's: arithmetic of 16 bits, cut off from
    # its wide end. What does not fit 16 bits (the products of the end) is not to be cut there
    for text in ("pp7=5", "pp7=40:hard"):
        model = vision_ffmpeg.to_model(f"ffmpeg -s 640x40 -pix_fmt gray -i a -vf {text} b")
        expect(f"{text} is written in parts", "void m" in vision_host.render(model), "no part of 16 bits")
        f = vision_host.load(model, 1, [*vision_host.FLAGS, "-D__EDG__"])
        for p in (check.rng.integers(0, 256, (40, 640), dtype=np.uint8), np.where(check.rng.random((40, 640)) < .5, 0, 255).astype(np.uint8)):
            expect(f"{text} in parts", np.array_equal(f(p), by_ort(model, [p])[0]))

    # Rows that read computed places, whose loops of 32-bit lanes are written without the narrow casts: rotate's blend
    # in 32-bit words, shear's in floats, deband's places
    for text in ("rotate=.1", "shear=shx=0.1:shy=0.05", "deband"):
        model = vision_ffmpeg.to_model(f"ffmpeg -s 640x40 -pix_fmt gray -i a -vf {text} b")
        c = vision_host.render(model)
        expect(f"{text} is written in parts", "int32_t j" in c, "no computed places")
        f = vision_host.load(model, 1, [*vision_host.FLAGS, "-D__EDG__"])
        for p in (check.rng.integers(0, 256, (40, 640), dtype=np.uint8), np.where(check.rng.random((40, 640)) < .5, 0, 255).astype(np.uint8)):
            expect(f"{text} in parts", np.array_equal(f(p), by_ort(model, [p])[0]))

    # Asm with 32- or 64-byte registers ends with vzeroupper: nfcc's scalar code is SSE's own, at half speed while the
    # upper halves are in use (shear's gathers were)
    asm = re.findall(r"__asm__ volatile\((.*?)\);", vision_host.render(vision_ffmpeg.to_model("ffmpeg -s 640x40 -pix_fmt gray -i a -vf deband b")), re.S)
    wide = [a for a in asm if "ymm" in a or "zmm" in a]
    expect("asm ends with vzeroupper", wide and all("vzeroupper" in a for a in wide), "one does not")

    # chromanr's mask rows: sums of 16 bits, cut off from their end in floats
    model = vision_ffmpeg.to_model("ffmpeg -s 640x40 -pix_fmt yuv420p -i a -vf chromanr -f rawvideo b")
    expect("chromanr is written in parts", "void m" in vision_host.render(model), "no part of 16 bits")
    planes = [check.rng.integers(0, 256, s, dtype=np.uint8) for s in ((40, 640), (20, 320), (20, 320))]
    got = vision_host.load(model, 1, [*vision_host.FLAGS, "-D__EDG__"])(*planes)
    expect("chromanr in parts", all(np.array_equal(a, b) for a, b in zip(got, by_ort(model, planes))))

    # Picks in asm (__EDG__) and in intrinsics, with AVX2: a block of 16 is taken from two windows of 16 bytes. chromanr reads
    # its chroma shifted and held at the edges: every second place fits them, every third does not and is a byte at a time
    if os.uname().machine == "x86_64":
        for step in (2, 3):
            model = vision_ffmpeg.to_model(f"ffmpeg -s 640x40 -pix_fmt yuv420p -i a -vf chromanr=sizew=12:sizeh=4:stepw={step} -f rawvideo b")
            expect(f"stepw={step} picks", "IMAGE_PICK(uint8_t" in vision_host.render(model), "no pick")
            want = by_ort(model, planes)
            for edg in ([], ["-D__EDG__"]):
                got = vision_host.load(model, 1, [*BUILDS["AVX2"], *edg])(*planes)
                expect(f"stepw={step} picked {edg}", all(np.array_equal(a, b) for a, b in zip(got, want)))

    from onnx import helper
    one = helper.make_model(helper.make_graph([helper.make_node("Relu", ["x"], ["y"])], "g", [vision_onnx.image("x", (9, 9))], [vision_onnx.image("y", (9, 9))]))
    refused("an operator that is not known", lambda: vision_host.render(one))
    refused("custom operators", lambda: vision_host.render(vision_onnx.build_custom((9, 9), ["negate"])))


def main():
    parts = {"commands": commands, "opencv": opencv, "code": code}
    which = sys.argv[1:] or list(parts)
    for p in which:
        parts[p]()
    print(f"{count - bad} of {count} checks of the front ends and the generated code hold ({' and '.join(which)})")
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
