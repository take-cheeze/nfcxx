#!/usr/bin/env python3
"""Filters over time (scripts/vision_ffmpeg_time.py) against ffmpeg: short videos of raw frames, every pixel of every frame.

FFMPEG, ONLY, SEED and KEEP are as in front.py; CHAINS is the number of random commands. Each model runs in ONNX Runtime, with
custom operators there, and as compiled code, on the frames that vision_ffmpeg.groups names.
"""
import fractions
import os
import random
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np

import front
import vision_ffmpeg
import vision_ffmpeg_text
import vision_host

FORMATS = ("gray", "gbrp", "yuv420p", "yuv422p")
HINTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "hints.txt")
P4 = ("yuv420p", "yuv422p", "yuv444p", "yuv440p")
CASES = [(f, c) for fs, cs in (
    (FORMATS, (
        "tmix", "tmix=5:1 2 3", "tmix=frames=4:weights=1 -.5 2 1:scale=.3:planes=5", "tmix=2", "tmix=4:2 2 2 2:.125", "tmix=1", "tmedian", "tmedian=2:planes=1", "tmedian=3:percentile=.8", "tblend=all_mode=difference",
        "tblend=c0_mode=average:c1_expr=max(A\\,B):all_opacity=.7", "tlut2=c0=(x+y)/2:c1=abs(x-y)", "amplify", "amplify=3:4.5:30:1:20:9", "amplify=1:1.7:255:0:planes=2",
        "atadenoise", "atadenoise=.3:1:.1:.4:.3:5:s=5", "atadenoise=0a=.2:0b=.8:a=s:s=7:p=1", "yadif", "yadif=1", "yadif=2:bff", "yadif=3:tff", "yadif=deint=interlaced",
        "bwdif", "bwdif=0", "bwdif=1:bff", "bwdif=0:tff", "w3fdif", "w3fdif=simple", "w3fdif=mode=frame:parity=bff", "w3fdif=simple:frame:tff", "phase=t", "phase=b", "phase=p")),
    (P4, ("dedot", "dedot=lt=.3:tl=.3:tc=.3:ct=.05", "dedot=dotcrawl:lt=0", "dedot=rainbows:tc=1:ct=0")),
    (("yuv420p",), ("kerndeint", "kerndeint=5:order=1:twoway=1", "kerndeint=20:map=1", "kerndeint=0:twoway=1")),
    ((*FORMATS, "rgb24"), (
        "weave", "weave=bottom", "doubleweave", "doubleweave=bottom", "separatefields", "telecine", "telecine=bottom:2332", "telecine=pattern=32", "telecine=pattern=5", "framestep=2", "framestep=3",
        "shuffleframes=1 0", "shuffleframes=2|0|1|1", "untile=2x2", "untile=1x4", "tile=2x1", "tile=3x3:nb_frames=4:margin=4:padding=6:color=red", "tile=2x2:padding=2")),
    (("gray", *P4), tuple(f"tinterlace={m}" for m in range(8)) + ("tinterlace=4:vlpf", "tinterlace=5:cvlpf", "interlace", "interlace=bff:complex", "interlace=lowpass=off")),
    # they hand on frames that they write again: a filter behind them that makes new ones reads them before that
    ((*FORMATS, "rgb24"), ("detelecine,negate", "detelecine=bottom:32,negate", "detelecine=pattern=2332,negate", "detelecine=pattern=8,negate")),
    (("gray", "yuv420p", "yuv422p", "gbrp"), ("thistogram,negate", "thistogram=w=5,negate", "thistogram=w=8:slide=frame,negate", "thistogram=w=8:slide=scroll:c=5,negate",
                                              "thistogram=w=7:slide=rscroll:d=parade,negate", "thistogram=w=9:d=overlay,negate", "thistogram=w=1,negate", "thistogram=w=9:d=parade:slide=scroll:c=1,negate")),
    # with others
    (("yuv420p", "gbrp"), (
        "yadif,tblend=all_mode=average", "tblend=all_mode=average,tmedian", "hflip,tmix,framestep=2", "yadif=1,negate,crop=30:20", "setfield=bff,yadif=1:auto:interlaced",
        "setfield=tff,bwdif=deint=interlaced", "setfield=tff,separatefields", "setfield=bff,w3fdif", "tile=2x2,avgblur", "avgblur=2,tile=2x1", "framestep=3,framestep=1")),
    (("yuv420p",), ("setfield=tff,tinterlace=6", "framestep=2,scale=40:30", "scale=40:32,yadif=1,format=gbrp", "tmix=2,format=gray", "kerndeint=map=1,negate", "format=gbrp,tmedian,format=yuv420p")),
    (("gray",), ("split[a][b];[a]tmix[c];[b][c]hstack", "split[a][b];[a]tmix[c];[b]tmix=5[d];[c][d]blend=all_mode=difference", "split[a][b];[a]yadif=1[c];[b]yadif=3[d];[c][d]hstack", "split[a][b];[a]tblend=all_mode=average[c];[b]tlut2=x[d];[c][d]vstack")),
    (("gray", *P4, "gbrp", "gbrap", "yuva420p"), ("tmidequalizer=1", "tmidequalizer", "tmidequalizer=radius=2:sigma=1", "tmidequalizer=3:0:5", "tmidequalizer=7:.9", "tmidequalizer=11")),
    (("yuv420p",), ("lut=y=val*val/255,tmidequalizer=2", "tmidequalizer=2,hflip", "negate,tmidequalizer=1,framestep=2")),
    (("yuv420p", "yuv422p", "yuv444p", "yuv440p"), ("framerate", "framerate=60", "framerate=fps=30:scene=3", "framerate=10", "framerate=100:interp_start=64:interp_end=200:flags=0",
                                                    "framerate=75:scene=0", "framerate=fps=40:scene=100", "negate,framerate=50,hflip")),
    # from frame to frame: the last frame and how much it changed
    (("rgb24", "bgr24"), ("photosensitivity", "photosensitivity=frames=4:t=3:skip=3", "photosensitivity=f=2:threshold=.1", "photosensitivity=bypass=1,negate", "photosensitivity=f=6:t=20")),
    (("yuva420p", "yuva422p", "yuva444p", "gbrap"), ("backgroundkey", "backgroundkey=threshold=0:similarity=.4", "backgroundkey=.3:.3:.2", "backgroundkey=1:.05:1")),
    (P4, ("signalstats=out=brng", "signalstats=out=tout:c=red", "signalstats=stat=tout+vrep:out=vrep:color=blue")),
    # at another rate, between two frames
    (("gray", "yuv420p", "yuva420p"), ("minterpolate=fps=50:mi_mode=dup", "minterpolate=mi_mode=blend", "minterpolate=fps=10:mi_mode=blend:scd=none",
                                       "minterpolate=fps=40:mi_mode=blend:scd_threshold=1")),
    # fields of the frames around
    (("gray", "yuv420p", "gbrp"), (f"fieldhint=hint={HINTS}:mode=pattern", f"negate,fieldhint={HINTS}:pattern,hflip")),
    (("yuv420p", "yuv422p", "yuv444p"), ("fieldmatch=combmatch=none", "fieldmatch=order=bff:combmatch=none", "fieldmatch=field=bottom:order=tff:combmatch=none:mchroma=0",
                                        "setfield=tff,fieldmatch=mode=pc:combmatch=none:y0=10:y1=30")),
    # a part of each frame, resized
    (("gray", "yuv420p", "yuv444p", "gbrp"), ("zoompan=z=1.5:x=iw/4:y=ih/4:d=1:s=80x60", "zoompan=z=zoom+0.7:x=iw/2-(iw/zoom/2):y=ih/2-(ih/zoom/2):d=1:s=56x64",
                                              "zoompan=d=1:s=33x25")),
    # by the number of the frame
    (("gbrp", "yuv420p", "yuv422p", "yuv444p", "rgb24"), ("fade=in:3:5", "fade=t=out:s=2:n=6", "fade=out:0:1", "fade=in:20:5", "fade=in:0:100000", "fade=in:s=2:nb_frames=7")),
    (("rgba", "argb", "bgra"), ("fade=in:3:5", "fade=out:1:6:color=red", "fade=t=in:s=1:n=4:alpha=1", "fade=t=out:n=7:c=navy")),
    (("gbrap", "yuva420p", "yuva444p"), ("fade=out:2:6", "fade=in:1:9:alpha=1")),
    (("yuv420p", "gbrp"), ("fade=in:2:3,tmix", "fade=out:1:9,yadif=1", "fade=in:2:4,framestep=2", "fade=in:2:6,tile=2x2", "reverse,fade=in:1:4", "trim=start_frame=3,fade=in:1:5",
                           "split[a][b];[a]fade=in:2:5[c];[b][c]hstack", "fade=in:0:4,tblend=all_mode=average", "fade=out:3:4,fade=in:0:3")),
    # by the levels of this frame and of those after it
    (("gray", "yuv420p", "yuv422p", "yuva420p"), ("deflicker", "deflicker=s=2", "deflicker=7:hm", "deflicker=size=3:mode=qm", "deflicker=12")),
    (("yuv420p",), ("lut=y=val*val/255,deflicker=4", "deflicker=3,hflip", "negate,deflicker", "deflicker,framestep=2")),
    # with the times set anew, which raw frames do not show
    (("gray", "yuv420p"), ("setpts=PTS", "trim=start_frame=3,setpts=PTS-STARTPTS", "select='not(mod(n,3))',setpts=N/(FRAME_RATE*TB)", "select='gt(n,2)',setpts=N/(FRAME_RATE*TB),tmix", "reverse,setpts=PTS-STARTPTS,hflip",
                           "trim=end_frame=7,setpts=N/(FRAME_RATE*TB),reverse")),
    # at another rate: the videos are of 25 frames a second
    (("gray", "yuv420p", "gbrp"), ("fps=10", "fps=50", "fps=30000/1001", "fps=7:round=up", "fps=7:round=down", "fps=12.5:round=zero", "fps=40:eof_action=pass", "fps=3", "fps=200", "fps=ntsc",
                                    "fps=10,tmix", "negate,fps=15,hflip")),
    (("yuv420p", "gbrp"), ("fps=30,fade=in:2:8",)),
    # from frame to frame
    (("gray", "gbrp", "yuv420p", "yuv422p"), ("lagfun", "lagfun=decay=1", "lagfun=decay=0", "lagfun=.5:planes=5", "lagfun=decay=.99", "lagfun=.001")),
    (("yuv420p",), ("negate,lagfun,hflip", "tmix,lagfun", "reverse,lagfun=.9", "lagfun,lagfun=.8:planes=1", "lagfun,fade=in:2:5", "trim=start_frame=3,lagfun",
                    "split[a][b];[a]lagfun[c];[b][c]hstack", "fps=10,lagfun")),
    # along the rows, down the columns and from frame to frame
    (tuple(P4), ("hqdn3d", "hqdn3d=8", "hqdn3d=1:2:3:4", "hqdn3d=20:15:30:25", "hqdn3d=luma_tmp=.001:chroma_spatial=50", "hqdn3d=100")),
    (("yuv420p",), ("negate,hqdn3d,hflip", "reverse,hqdn3d=10", "hqdn3d,hqdn3d=2", "trim=start_frame=3,hqdn3d", "split[a][b];[a]hqdn3d[c];[b][c]hstack",
                    "hqdn3d,scale=80:60")),
    (("gray", *P4, "rgb24"), ("split[a][b];[a][b]freezeframes=first=2:last=5:replace=8", "split[a][b];[a][b]freezeframes=first=4:last=9:replace=1",
                              "split[a][b];[a][b]freezeframes=first=3:last=3:replace=3", "split[a][b];[a][b]freezeframes", "split[a][b];[a][b]freezeframes=first=9:last=30:replace=2",
                              "split[a][b];[a][b]freezeframes=first=4:last=2:replace=0", "split[a][b];[a][b]freezeframes=first=2:last=4:replace=12",
                              "split[a][b];[a][b]freezeframes=first=2:last=4:replace=99")),
    # frames taken out, again or in another order, and frames that one of the pattern's is made of
    (("gray", *P4, "rgb24"), (
        "trim=start_frame=3", "trim=end_frame=5", "trim=start_frame=2:end_frame=9", "reverse", "tpad=start=3:start_mode=clone", "tpad=stop=4:stop_mode=clone",
        "tpad=start=2:stop=2:start_mode=clone:stop_mode=clone", "loop=loop=2:size=3:start=4", "loop=2:3", "loop=loop=1:size=50:start=2", "loop=loop=3:size=1:start=1", "loop=loop=2:size=4:start=30",
        "random=frames=4:seed=7", "random=frames=2:seed=4294967295", "random=seed=1", "select='not(mod(n,3))'", "select='eq(mod(n,5),1)+eq(mod(n,5),3)'", "select='gte(n,5)'", "select='lt(n,4)'",
        "select='between(n,2,6)'", "select='gt(n,3)*not(mod(n,2))'")),
    (("yuv420p",), (
        "trim=start_frame=2,tmix", "reverse,tmedian", "tpad=start=2:start_mode=clone,yadif", "negate,reverse,crop=30:20", "trim=start_frame=1,reverse,framestep=2", "reverse,trim=end_frame=6",
        "loop=2:3:2,trim=start_frame=2:end_frame=11", "random=frames=3:seed=9,tblend=all_mode=difference", "select='not(mod(n,2))',bwdif", "reverse,bwdif=1", "tpad=stop=4:stop_mode=clone,tile=2x2")),
    (("gray",), (
        "split[a][b];[a]negate[c];[c][b]streamselect=map=1", "split[a][b];[a]negate[c];[b][c]streamselect=map=0",
        "reverse,split[a][b];[a]negate[c];[b][c]hstack", "split[a][b];[a]negate[c];[c][b]interleave", "split=3[a][b][c];[a]negate[d];[b]hflip[e];[d][e][c]interleave=3,framestep=1",
        "reverse,split[a][b];[b]vflip[c];[a][c]interleave,hflip")),
) for f in fs for c in cs]
REFUSED = ["tmix,tmix", "framestep=2,tmix", "yadif=1,tmedian", "split[a][b];[a]framestep=2[c];[b][c]hstack", "tmix=99", "tmedian=60", "phase", "phase=A", "atadenoise=0s=3", "telecine=pattern=ab",
           "telecine=pattern=0", "shuffleframes=1 0 -1", "shuffleframes=5", "tile=2x2:overlap=1", "tile=3x3:nb_frames=4", "tile=0x2", "untile=3x3", "kerndeint", "doubleweave,yadif", "weave,yadif=deint=interlaced", "tinterlace=9", "bwdif=3",
           "framerate=ntsc", "tmix,framerate", "tmidequalizer=17", "tmix,tmidequalizer", "framestep=2,tmidequalizer",
           "format=yuv420p,tile=2x2:padding=1", "split[a][b];[a]tmedian[c];[b][c]hstack",
           "minterpolate", "minterpolate=fps=90001/3000:mi_mode=dup", "tmix,minterpolate=mi_mode=dup", "fieldhint", "fieldmatch", f"fieldhint={HINTS}", "tmix,fieldmatch=combmatch=none",
           "trim=start=1", "trim=duration=1", "tpad=start=2", "tpad=stop=2", "tpad=stop=-1:stop_mode=clone", "loop=-1:3", "random", "select='n'", "select='mod(n,3)+n'", "select='gt(t,1)'", "select='not(mod(n,2))':n=2",
           "fade=in:st=1", "fade=out:d=1", "tmix,fade", "yadif=1,fade", "framestep=2,fade", "fade,reverse", "fade=in:0:5,trim=end_frame=3", "fade=alpha=1", "format=gray,fade",
           "fps=10,reverse,fps=5", "fps=60,reverse", "yadif,fps=15", "trim=start_frame=2,fps=10", "fps=10,trim=end_frame=3", "tmix,fps=10", "fps=10:start_time=1", "fps=0",
           "deflicker=mode=gm", "deflicker=mode=median", "deflicker=200", "framestep=2,deflicker", "format=gbrp,deflicker",
           "lagfun,tmix", "lagfun,framestep=2", "lagfun,reverse", "yadif=1,lagfun", "framestep=2,tile=2x2,lagfun", "lagfun=decay=.9999", "negate,mpdecimate", "reverse,decimate", "scale=40:32,thumbnail", "mpdecimate,reverse", "decimate,setpts=N/FRAME_RATE/TB", "tmix,mpdecimate", "lagfun,thumbnail",
           "decimate=ppsrc=1", "decimate=mixed=1", "decimate=blockx=12", "format=gray,mpdecimate", "thumbnail=1001",
           "split[a][b];[b]hflip[c];[a][c]freezeframes", "setpts=2*PTS", "setpts=N/FRAME_RATE/TB", "setpts=PTS/TB", "select='not(mod(n,2))',setpts=PTS-STARTPTS", "tmix,setpts=PTS-STARTPTS",
           "tmix,reverse", "framestep=2,trim=start_frame=1", "yadif,tpad=stop=1:stop_mode=clone", "split[a][b];[a]reverse[c];[b][c]hstack", "streamselect=map=2", "streamselect=map=1 0",
           "detelecine=pattern=203", "detelecine=pattern=1", "detelecine=start_frame=1", "detelecine,tmix", "thistogram,tmix", "thistogram=envelope=1",
           "thistogram=slide=picture"]


# frames kept by what is in them: longer videos, with frames that are there more than once
CONTENT = [(f, c, size, n) for fs, size, n, cs in (
    (("yuv420p", "yuv444p", "gbrp", "yuva420p"), (56, 64), 40, ("mpdecimate", "mpdecimate=max=2", "mpdecimate=max=-2", "mpdecimate=keep=2:frac=1", "mpdecimate=hi=200:lo=100:frac=0", "mpdecimate=hi=0:lo=0",
                                                                 "mpdecimate,hflip")),
    (("yuv420p", "gbrp"), (56, 64), 40, ("mpdecimate,setpts=N/(FRAME_RATE*TB),tmix", "mpdecimate,lagfun")),
    (("gray", "yuv420p", "yuv422p", "yuva444p"), (64, 96), 43, ("decimate", "decimate=2", "decimate=cycle=7:dupthresh=0", "decimate=4:100:0", "decimate=blockx=8:blocky=16:chroma=0", "decimate=scthresh=.5:dupthresh=.1",
                                                                 "decimate,negate")),
    (("gray", "yuv420p"), (64, 96), 43, ("decimate,tmix", "decimate=3,lagfun=.7")),
    (("yuv420p", "gbrp", "rgb24", "argb", "abgr", "rgba", "yuv444p", "gbrap"), (48, 40), 43, ("thumbnail=4", "thumbnail=n=10", "thumbnail=2,hflip")),
    (("yuv420p", "gbrp", "rgb24"), (48, 40), 43, ("thumbnail=7,setpts=N/(FRAME_RATE*TB)",)),
    (("yuv420p",), (48, 40), 230, ("thumbnail",)),
) for f in fs for c in cs]
TIMING = (1, fractions.Fraction(25))  # of raw frames


def repeats(frames, seed):
    """The same video with frames that are there twice or more, and ones that differ by little from the one before."""
    r = np.random.default_rng(seed)
    out = []
    for f in frames:
        out.append(f)
        while r.random() < .5:
            out.append([np.clip(p + (r.integers(0, 40, p.shape) == 0) * r.integers(-9, 10, p.shape), 0, 255).astype(np.uint8) for p in out[-1]] if r.random() < .6 else out[-1])
    return out[:len(frames)]


def telecined(fmt, w, h, n, seed):
    """Frames of which the fields are of two times of a picture that moves, three and two in turn, with a little noise."""
    r = np.random.default_rng(seed)
    pictures = [r.integers(0, 4, (s[0], s[1] // 3 + 1) if len(s) == 2 else s).repeat(3, 1)[:, :s[1]] * 60 + 30 for s in vision_ffmpeg.Frame(fmt, w, h).shape()]
    at = lambda k: [np.clip(np.roll(p, 5 * k, 1) + r.integers(-2, 3, p.shape), 0, 255).astype(np.uint8) for p in pictures]
    moments = [at(k) for k in range(n + 2)]
    out = []
    for i in range(n):
        a, b = divmod(i, 5)
        top, bottom = [(0, 0), (1, 1), (1, 2), (2, 3), (3, 3)][b]
        out.append([np.where(np.arange(p.shape[0])[:, None] % 2 == 0, p, q) for p, q in zip(moments[4 * a + top], moments[4 * a + bottom])])
    return out


def video(fmt, w, h, n, seed):
    """Frames with noise, still parts and parts that move or change by little, so that the filters take all their ways."""
    r = np.random.default_rng(seed)
    out = []
    shapes = vision_ffmpeg.Frame(fmt, w, h).shape()
    base = [r.integers(0, 256, s, dtype=np.int64) for s in shapes]
    soft = [np.cumsum(r.integers(-6, 7, s), axis=1) + 128 for s in shapes]
    for i in range(n):
        planes = []
        for b, s in zip(base, soft):
            p = np.where(np.arange(s.shape[0]).reshape((-1,) + (1,) * (s.ndim - 1)) % 16 < 8, np.roll(s, i, axis=1), b)
            p = p + r.integers(-1, 2, p.shape) * r.integers(0, (1, 4, 13)[i % 3] + 1, p.shape)
            planes.append(np.clip(p, 0, 255).astype(np.uint8))
        out.append(planes)
    return out


def randoms(r):
    for _ in range(int(os.environ.get("CHAINS", "80"))):
        def pick(*a):
            return r.choice(a)

        def x(a, b):
            return round(r.uniform(a, b), 2)
        parity = pick("tff", "bff", "auto")
        text = pick(
            f"tmix={(n := r.randint(1, 7))}:{' '.join(str(x(.1, 2)) for _ in range(n))}", f"tmedian={r.randint(1, 3)}:percentile={x(0, 1)}", f"tblend=all_mode={pick(*front.MODES)}:all_opacity={x(0, 1)}",
            f"amplify={r.randint(1, 4)}:{x(0, 9)}:{x(0, 60)}:{x(0, 9)}:{x(0, 40)}:{x(0, 40)}", f"atadenoise=0a={x(.01, .3)}:0b={x(.01, 5)}:1a={x(.01, .3)}:s={r.randint(5, 11)}:a={pick('p', 's')}",
            f"dedot=lt={x(0, .3)}:tl={x(0, .3)}:tc={x(0, .3)}:ct={x(0, .1)}", f"yadif={r.randint(0, 3)}:{parity}", f"bwdif={r.randint(0, 1)}:{parity}", f"w3fdif={r.randint(0, 1)}:{r.randint(0, 1)}:{parity}",
            f"kerndeint={r.randint(0, 40)}:order={r.randint(0, 1)}:twoway={r.randint(0, 1)}", f"telecine={pick('t', 'b')}:{r.randint(1, 999)}", f"tinterlace={r.randint(0, 7)}",
            f"interlace={pick('tff', 'bff')}:{r.randint(0, 2)}", "doubleweave", "separatefields")
        around = [pick("negate", "hflip", "avgblur=2", "crop=iw-4:ih-4:2:2", "scale=40:32", "median", "lut=val/2") for _ in range(2)]
        parts = [around[0]] * (r.random() < .4) + [text] + [around[1]] * (r.random() < .4)
        if r.random() < .3:
            parts.append(pick("tblend=all_mode=average", "tmedian", "framestep=2", "tile=2x1", "weave"))
        yield pick("gray", *P4, "gbrp"), ",".join(parts), (2 * r.randint(4, 40), 4 * r.randint(3, 16)), r.randint(1, 12)
    # frames taken out, again or in another order, one after the other and before a filter over time
    for _ in range(int(os.environ.get("CHAINS", "80"))):
        def order():
            k = r.randint(2, 6)
            return r.choice((f"trim=start_frame={r.randint(0, 6)}:end_frame={r.randint(1, 14)}", "reverse", f"tpad={r.randint(0, 3)}:{r.randint(0, 3)}:start_mode=clone:stop_mode=clone",
                             f"loop={r.randint(1, 3)}:{r.randint(1, 8)}:{r.randint(0, 9)}", f"random={r.randint(2, 9)}:{r.randint(0, 2 ** 32 - 1)}",
                             f"select='eq(mod(n,{k}),{r.randrange(k)})+lt(n,{r.randint(0, 4)})'", f"select='between(n,{r.randint(0, 5)},{r.randint(3, 12)})+not(mod(n,{k}))'"))
        parts = [order() for _ in range(r.randint(1, 3))]
        if r.random() < .5:
            parts.append(r.choice(("tmix", "yadif", "bwdif=1", "framestep=2", "tmedian", "tblend=all_mode=average", "negate", "hflip")))
        yield r.choice(("gray", "yuv420p", "gbrp")), ",".join(parts), (2 * r.randint(8, 24), 4 * r.randint(3, 10)), r.randint(1, 24)


def main():
    like = vision_ffmpeg.probe(front.FFMPEG)
    have = subprocess.run([front.FFMPEG, "-hide_banner", "-filters"], capture_output=True, text=True).stdout.split()
    only, seed = os.environ.get("ONLY"), int(os.environ.get("SEED", "4"))
    maybe = [(*c, True) for c in randoms(random.Random(seed))]
    cases = [(f, c, (56, 64), 12, False) for f, c in CASES] + [(*c, False) for c in CONTENT] + maybe
    left = [c for c in cases if any(f[0] not in have for chain in vision_ffmpeg_text.parse_graph(c[1]) for f in chain)]
    cases = [c for c in cases if c not in left and (not only or re.search(only, c[1]))]
    if left:
        print(f"{len(left)} commands have filters that this ffmpeg was built without")

    def against(i, case):
        fmt, graph, (w, h), n, some = case
        cmd = front.command(fmt, w, h, graph, "-filter_complex" if ";" in graph else "-vf", "-fps_mode passthrough")
        frames = (telecined if "fieldmatch" in graph and i % 2 else video)(fmt, w, h, n, i)
        if re.search("decimate|thumbnail", graph):
            frames = repeats(frames, i)
        try:
            models = {(): vision_ffmpeg.to_model(cmd, like=like, timing=TIMING)}
            runs = list(vision_ffmpeg.groups(models[()], n, frames.__getitem__))
        except ValueError as e:
            return None if some else str(e)
        for _, _, edges in runs:
            if tuple(edges) not in models:
                models[tuple(edges)] = vision_ffmpeg.to_model(cmd, like=like, edge=edges, timing=TIMING)
        run = subprocess.run([front.FFMPEG, *cmd[1:]], input=b"".join(p.tobytes() for f in frames for p in f), capture_output=True, timeout=60)
        kernels = {k: vision_host.load(m, i % 3 + 1, list(front.BUILDS.values())[i % 3] if os.uname().machine == "x86_64" else None) for k, m in models.items()}
        custom = {k: vision_ffmpeg.to_model(cmd, like=like, edge=k, custom=True, timing=TIMING) for k in models}
        if not all(front.standard(m) for m in models.values()):
            return "custom operators"
        size, got = len(vision_ffmpeg.window(models[()])["after"]), []
        kept = vision_ffmpeg.window(models[()])["state"][0]  # planes that go from each frame to the next
        state = [np.zeros(s, np.uint8) for s in kernels[()].inputs[len(kernels[()].inputs) - kept:]]
        for j, (numbers, count, edges) in enumerate(runs):
            k = tuple(edges)
            x = [p for t in numbers for p in frames[t]] + list(numbers.counted) + state
            y = kernels[k](*x)
            y = list(y) if isinstance(y, tuple) else [y]
            if j < 2 or edges:
                for m, how in ((models[k], "ONNX Runtime"), (custom[k], "custom operators")):
                    if not front.same(front.by_ort(m, x), y):
                        return f"the code of run {j} against {how}"
            y, state = y[:len(y) - kept], y[len(y) - kept:]
            got += [p.tobytes() for p in y[:len(y) // size * count]]
        got = b"".join(got)
        if run.returncode or got != run.stdout:
            return f"{len(got)} bytes against {len(run.stdout)}, {sum(a != b for a, b in zip(got, run.stdout))} differ {run.stderr[-200:]}"
        return ""

    def one(case):
        try:
            return case[1], against(*case)
        except Exception as e:  # noqa: BLE001 - so that one run tells of all the cases
            return case[1], f"{type(e).__name__}: {e}"
    no = 0
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for (fmt, graph, size, n, _), why in pool.map(one, enumerate(cases)):
            if why is None:
                no += 1
            else:
                front.expect(f"{fmt} {size} {n} frames {graph}", not why, why)
    print(f"{no} of {len(maybe)} random commands have no model")
    if not only:
        for text in REFUSED:
            front.refused(f"the filters {text}", lambda t=text: vision_ffmpeg.to_model(front.command("gray", 56, 64, t), like=like, timing=TIMING))
        front.refused("a scrolled parade of several components", lambda: vision_ffmpeg.to_model(
            front.command("yuv444p", 56, 64, "thistogram=d=parade:slide=scroll"), like=like, timing=TIMING))
        front.refused("frames whose field order is not known", lambda: vision_ffmpeg.filters("yadif", 56, 64, "gray", field="?"))
        model = vision_ffmpeg.to_model(front.command("gray", 56, 64, "tile=2x2"), like=like)
        front.refused("a rest of the video", lambda: list(vision_ffmpeg.groups(model, 7)))
    print(f"{front.count - front.bad} of {front.count} videos hold")
    return front.bad != 0


if __name__ == "__main__":
    sys.exit(main())
