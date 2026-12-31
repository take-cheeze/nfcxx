#!/usr/bin/env ruby
# frozen_string_literal: true
# Filters over time of the Ruby front end (scripts/uopgen/vision) against ffmpeg: short videos of raw frames, every pixel of
# every frame. The port of frames.py.
#
# FFMPEG, ONLY, SEED and KEEP are as in front.py; CHAINS is the number of random commands. Each model runs in ONNX Runtime, with
# custom operators there, and as compiled code, on the frames that FFmpeg.groups names. ONNX Runtime is reached through peer.rb,
# and so are the frames' pixels, which NumPy's generator makes.
require "open3"
require "etc"
require "digest/sha2"
require "fileutils"
require_relative "peer"
require_relative "../../../scripts/uopgen/vision"
require_relative "../../../scripts/uopgen/vision/load"
require_relative "../../../scripts/uopgen/vision/view"
require_relative "../../../scripts/uopgen/vision/probe"

V = UopGen::Vision
F = V::FFmpeg
FFMPEG = ENV.fetch("FFMPEG", "ffmpeg")
MODES = %w[addition grainmerge and average burn darken difference grainextract divide dodge exclusion extremity freeze glow
           hardlight hardmix heat lighten linearlight multiply multiply128 negation normal or overlay phoenix pinlight reflect
           screen softlight subtract vividlight xor softdifference geometric harmonic hardoverlay].freeze
BUILDS = { "this machine" => V::Host::FLAGS, "AVX2" => ["-O2", "-mavx2", "-fopenmp"],
           "x86-64" => ["-O1", "-fopenmp", "-fsanitize=undefined", "-fno-sanitize-recover=all"] }.freeze

# Python's random.Random(seed): MT19937 seeded by init_by_array and read the way CPython reads it, so the same random
# commands. (Ruby's Random seeds a small number another way.)
class PyRandom
  N = 624
  M32 = 0xffffffff

  def initialize(seed)
    key = [seed.abs & M32]
    key << (seed.abs >> (32 * key.size) & M32) while seed.abs >> (32 * key.size) > 0
    @mt = [19_650_218]
    (1...N).each { |i| @mt[i] = (1_812_433_253 * (@mt[i - 1] ^ (@mt[i - 1] >> 30)) + i) & M32 }
    i = 1
    j = 0
    [N, key.size].max.times do
      @mt[i] = ((@mt[i] ^ ((@mt[i - 1] ^ (@mt[i - 1] >> 30)) * 1_664_525)) + key[j] + j) & M32
      i += 1
      j = (j + 1) % key.size
      (@mt[0] = @mt[N - 1]) && (i = 1) if i >= N
    end
    (N - 1).times do
      @mt[i] = ((@mt[i] ^ ((@mt[i - 1] ^ (@mt[i - 1] >> 30)) * 1_566_083_941)) - i) & M32
      i += 1
      (@mt[0] = @mt[N - 1]) && (i = 1) if i >= N
    end
    @mt[0] = 0x80000000
    @at = N
  end

  def word
    if @at >= N
      N.times do |k|
        y = (@mt[k] & 0x80000000) | (@mt[(k + 1) % N] & 0x7fffffff)
        @mt[k] = @mt[(k + 397) % N] ^ (y >> 1) ^ (y.odd? ? 0x9908b0df : 0)
      end
      @at = 0
    end
    y = @mt[@at]
    @at += 1
    y ^= y >> 11
    y ^= (y << 7) & 0x9d2c5680
    y ^= (y << 15) & 0xefc60000
    y ^ (y >> 18)
  end

  def random = ((word >> 5) * 67_108_864 + (word >> 6)) / 9_007_199_254_740_992.0

  def bits(k)
    got = 0
    (0...k).step(32) { |at| got |= (word >> [32 - (k - at), 0].max) << at }
    got
  end

  def below(n)
    k = n.bit_length
    loop do
      got = bits(k)
      return got if got < n
    end
  end

  def randrange(n) = below(n)
  def randint(a, b) = a + below(b - a + 1)
  def uniform(a, b) = a + (b - a) * random
  def choice(list) = list[below(list.size)]
end

FORMATS = ["gray", "gbrp", "yuv420p", "yuv422p"]
HINTS = File.join(__dir__, "hints.txt")
P4 = ["yuv420p", "yuv422p", "yuv444p", "yuv440p"]
CASES = [
    [FORMATS, [
        "tmix", "tmix=5:1 2 3", "tmix=frames=4:weights=1 -.5 2 1:scale=.3:planes=5", "tmix=2", "tmix=4:2 2 2 2:.125", "tmix=1", "tmedian", "tmedian=2:planes=1", "tmedian=3:percentile=.8", "tblend=all_mode=difference",
        "tblend=c0_mode=average:c1_expr=max(A\\,B):all_opacity=.7", "tlut2=c0=(x+y)/2:c1=abs(x-y)", "amplify", "amplify=3:4.5:30:1:20:9", "amplify=1:1.7:255:0:planes=2",
        "atadenoise", "atadenoise=.3:1:.1:.4:.3:5:s=5", "atadenoise=0a=.2:0b=.8:a=s:s=7:p=1", "yadif", "yadif=1", "yadif=2:bff", "yadif=3:tff", "yadif=deint=interlaced",
        "bwdif", "bwdif=0", "bwdif=1:bff", "bwdif=0:tff", "w3fdif", "w3fdif=simple", "w3fdif=mode=frame:parity=bff", "w3fdif=simple:frame:tff", "phase=t", "phase=b", "phase=p"]],
    [P4, ["dedot", "dedot=lt=.3:tl=.3:tc=.3:ct=.05", "dedot=dotcrawl:lt=0", "dedot=rainbows:tc=1:ct=0"]],
    [["yuv420p",], ["kerndeint", "kerndeint=5:order=1:twoway=1", "kerndeint=20:map=1", "kerndeint=0:twoway=1"]],
    [[*FORMATS, "rgb24"], [
        "weave", "weave=bottom", "doubleweave", "doubleweave=bottom", "separatefields", "telecine", "telecine=bottom:2332", "telecine=pattern=32", "telecine=pattern=5", "framestep=2", "framestep=3",
        "shuffleframes=1 0", "shuffleframes=2|0|1|1", "untile=2x2", "untile=1x4", "tile=2x1", "tile=3x3:nb_frames=4:margin=4:padding=6:color=red", "tile=2x2:padding=2"]],
    [["gray", *P4], (0...8).map { |m| "tinterlace=#{m}" } + ["tinterlace=4:vlpf", "tinterlace=5:cvlpf", "interlace", "interlace=bff:complex", "interlace=lowpass=off"]],
    # they hand on frames that they write again: a filter behind them that makes new ones reads them before that
    [[*FORMATS, "rgb24"], ["detelecine,negate", "detelecine=bottom:32,negate", "detelecine=pattern=2332,negate", "detelecine=pattern=8,negate"]],
    [["gray", "yuv420p", "yuv422p", "gbrp"], ["thistogram,negate", "thistogram=w=5,negate", "thistogram=w=8:slide=frame,negate", "thistogram=w=8:slide=scroll:c=5,negate",
                                              "thistogram=w=7:slide=rscroll:d=parade,negate", "thistogram=w=9:d=overlay,negate", "thistogram=w=1,negate", "thistogram=w=9:d=parade:slide=scroll:c=1,negate"]],
    # with others
    [["yuv420p", "gbrp"], [
        "yadif,tblend=all_mode=average", "tblend=all_mode=average,tmedian", "hflip,tmix,framestep=2", "yadif=1,negate,crop=30:20", "setfield=bff,yadif=1:auto:interlaced",
        "setfield=tff,bwdif=deint=interlaced", "setfield=tff,separatefields", "setfield=bff,w3fdif", "tile=2x2,avgblur", "avgblur=2,tile=2x1", "framestep=3,framestep=1"]],
    [["yuv420p",], ["setfield=tff,tinterlace=6", "framestep=2,scale=40:30", "scale=40:32,yadif=1,format=gbrp", "tmix=2,format=gray", "kerndeint=map=1,negate", "format=gbrp,tmedian,format=yuv420p"]],
    [["gray",], ["split[a][b];[a]tmix[c];[b][c]hstack", "split[a][b];[a]tmix[c];[b]tmix=5[d];[c][d]blend=all_mode=difference", "split[a][b];[a]yadif=1[c];[b]yadif=3[d];[c][d]hstack", "split[a][b];[a]tblend=all_mode=average[c];[b]tlut2=x[d];[c][d]vstack"]],
    [["gray", *P4, "gbrp", "gbrap", "yuva420p"], ["tmidequalizer=1", "tmidequalizer", "tmidequalizer=radius=2:sigma=1", "tmidequalizer=3:0:5", "tmidequalizer=7:.9", "tmidequalizer=11"]],
    [["yuv420p",], ["lut=y=val*val/255,tmidequalizer=2", "tmidequalizer=2,hflip", "negate,tmidequalizer=1,framestep=2"]],
    [["yuv420p", "yuv422p", "yuv444p", "yuv440p"], ["framerate", "framerate=60", "framerate=fps=30:scene=3", "framerate=10", "framerate=100:interp_start=64:interp_end=200:flags=0",
                                                    "framerate=75:scene=0", "framerate=fps=40:scene=100", "negate,framerate=50,hflip"]],
    # from frame to frame: the last frame and how much it changed
    [["rgb24", "bgr24"], ["photosensitivity", "photosensitivity=frames=4:t=3:skip=3", "photosensitivity=f=2:threshold=.1", "photosensitivity=bypass=1,negate", "photosensitivity=f=6:t=20"]],
    [["yuva420p", "yuva422p", "yuva444p", "gbrap"], ["backgroundkey", "backgroundkey=threshold=0:similarity=.4", "backgroundkey=.3:.3:.2", "backgroundkey=1:.05:1"]],
    [P4, ["signalstats=out=brng", "signalstats=out=tout:c=red", "signalstats=stat=tout+vrep:out=vrep:color=blue"]],
    # at another rate, between two frames
    [["gray", "yuv420p", "yuva420p"], ["minterpolate=fps=50:mi_mode=dup", "minterpolate=mi_mode=blend", "minterpolate=fps=10:mi_mode=blend:scd=none",
                                       "minterpolate=fps=40:mi_mode=blend:scd_threshold=1"]],
    # fields of the frames around
    [["gray", "yuv420p", "gbrp"], ["fieldhint=hint=#{HINTS}:mode=pattern", "negate,fieldhint=#{HINTS}:pattern,hflip"]],
    [["yuv420p", "yuv422p", "yuv444p"], ["fieldmatch=combmatch=none", "fieldmatch=order=bff:combmatch=none", "fieldmatch=field=bottom:order=tff:combmatch=none:mchroma=0",
                                        "setfield=tff,fieldmatch=mode=pc:combmatch=none:y0=10:y1=30"]],
    # a part of each frame, resized
    [["gray", "yuv420p", "yuv444p", "gbrp"], ["zoompan=z=1.5:x=iw/4:y=ih/4:d=1:s=80x60", "zoompan=z=zoom+0.7:x=iw/2-(iw/zoom/2):y=ih/2-(ih/zoom/2):d=1:s=56x64",
                                              "zoompan=d=1:s=33x25"]],
    # by the number of the frame
    [["gbrp", "yuv420p", "yuv422p", "yuv444p", "rgb24"], ["fade=in:3:5", "fade=t=out:s=2:n=6", "fade=out:0:1", "fade=in:20:5", "fade=in:0:100000", "fade=in:s=2:nb_frames=7"]],
    [["rgba", "argb", "bgra"], ["fade=in:3:5", "fade=out:1:6:color=red", "fade=t=in:s=1:n=4:alpha=1", "fade=t=out:n=7:c=navy"]],
    [["gbrap", "yuva420p", "yuva444p"], ["fade=out:2:6", "fade=in:1:9:alpha=1"]],
    [["yuv420p", "gbrp"], ["fade=in:2:3,tmix", "fade=out:1:9,yadif=1", "fade=in:2:4,framestep=2", "fade=in:2:6,tile=2x2", "reverse,fade=in:1:4", "trim=start_frame=3,fade=in:1:5",
                           "split[a][b];[a]fade=in:2:5[c];[b][c]hstack", "fade=in:0:4,tblend=all_mode=average", "fade=out:3:4,fade=in:0:3"]],
    # by the levels of this frame and of those after it
    [["gray", "yuv420p", "yuv422p", "yuva420p"], ["deflicker", "deflicker=s=2", "deflicker=7:hm", "deflicker=size=3:mode=qm", "deflicker=12"]],
    [["yuv420p",], ["lut=y=val*val/255,deflicker=4", "deflicker=3,hflip", "negate,deflicker", "deflicker,framestep=2"]],
    # with the times set anew, which raw frames do not show
    [["gray", "yuv420p"], ["setpts=PTS", "trim=start_frame=3,setpts=PTS-STARTPTS", "select='not(mod(n,3))',setpts=N/(FRAME_RATE*TB)", "select='gt(n,2)',setpts=N/(FRAME_RATE*TB),tmix", "reverse,setpts=PTS-STARTPTS,hflip",
                           "trim=end_frame=7,setpts=N/(FRAME_RATE*TB),reverse"]],
    # at another rate: the videos are of 25 frames a second
    [["gray", "yuv420p", "gbrp"], ["fps=10", "fps=50", "fps=30000/1001", "fps=7:round=up", "fps=7:round=down", "fps=12.5:round=zero", "fps=40:eof_action=pass", "fps=3", "fps=200", "fps=ntsc",
                                    "fps=10,tmix", "negate,fps=15,hflip"]],
    [["yuv420p", "gbrp"], ["fps=30,fade=in:2:8",]],
    # from frame to frame
    [["gray", "gbrp", "yuv420p", "yuv422p"], ["lagfun", "lagfun=decay=1", "lagfun=decay=0", "lagfun=.5:planes=5", "lagfun=decay=.99", "lagfun=.001"]],
    [["yuv420p",], ["negate,lagfun,hflip", "tmix,lagfun", "reverse,lagfun=.9", "lagfun,lagfun=.8:planes=1", "lagfun,fade=in:2:5", "trim=start_frame=3,lagfun",
                    "split[a][b];[a]lagfun[c];[b][c]hstack", "fps=10,lagfun"]],
    # along the rows, down the columns and from frame to frame
    [P4, ["hqdn3d", "hqdn3d=8", "hqdn3d=1:2:3:4", "hqdn3d=20:15:30:25", "hqdn3d=luma_tmp=.001:chroma_spatial=50", "hqdn3d=100"]],
    [["yuv420p",], ["negate,hqdn3d,hflip", "reverse,hqdn3d=10", "hqdn3d,hqdn3d=2", "trim=start_frame=3,hqdn3d", "split[a][b];[a]hqdn3d[c];[b][c]hstack",
                    "hqdn3d,scale=80:60"]],
    [["gray", *P4, "rgb24"], ["split[a][b];[a][b]freezeframes=first=2:last=5:replace=8", "split[a][b];[a][b]freezeframes=first=4:last=9:replace=1",
                              "split[a][b];[a][b]freezeframes=first=3:last=3:replace=3", "split[a][b];[a][b]freezeframes", "split[a][b];[a][b]freezeframes=first=9:last=30:replace=2",
                              "split[a][b];[a][b]freezeframes=first=4:last=2:replace=0", "split[a][b];[a][b]freezeframes=first=2:last=4:replace=12",
                              "split[a][b];[a][b]freezeframes=first=2:last=4:replace=99"]],
    # frames taken out, again or in another order, and frames that one of the pattern's is made of
    [["gray", *P4, "rgb24"], [
        "trim=start_frame=3", "trim=end_frame=5", "trim=start_frame=2:end_frame=9", "reverse", "tpad=start=3:start_mode=clone", "tpad=stop=4:stop_mode=clone",
        "tpad=start=2:stop=2:start_mode=clone:stop_mode=clone", "loop=loop=2:size=3:start=4", "loop=2:3", "loop=loop=1:size=50:start=2", "loop=loop=3:size=1:start=1", "loop=loop=2:size=4:start=30",
        "random=frames=4:seed=7", "random=frames=2:seed=4294967295", "random=seed=1", "select='not(mod(n,3))'", "select='eq(mod(n,5),1)+eq(mod(n,5),3)'", "select='gte(n,5)'", "select='lt(n,4)'",
        "select='between(n,2,6)'", "select='gt(n,3)*not(mod(n,2))'"]],
    [["yuv420p",], [
        "trim=start_frame=2,tmix", "reverse,tmedian", "tpad=start=2:start_mode=clone,yadif", "negate,reverse,crop=30:20", "trim=start_frame=1,reverse,framestep=2", "reverse,trim=end_frame=6",
        "loop=2:3:2,trim=start_frame=2:end_frame=11", "random=frames=3:seed=9,tblend=all_mode=difference", "select='not(mod(n,2))',bwdif", "reverse,bwdif=1", "tpad=stop=4:stop_mode=clone,tile=2x2"]],
    [["gray",], [
        "split[a][b];[a]negate[c];[c][b]streamselect=map=1", "split[a][b];[a]negate[c];[b][c]streamselect=map=0",
        "reverse,split[a][b];[a]negate[c];[b][c]hstack", "split[a][b];[a]negate[c];[c][b]interleave", "split=3[a][b][c];[a]negate[d];[b]hflip[e];[d][e][c]interleave=3,framestep=1",
        "reverse,split[a][b];[b]vflip[c];[a][c]interleave,hflip"]],
].flat_map { |fs, cs| fs.product(cs) }
REFUSED = ["tmix,tmix", "framestep=2,tmix", "yadif=1,tmedian", "split[a][b];[a]framestep=2[c];[b][c]hstack", "tmix=99", "tmedian=60", "phase", "phase=A", "atadenoise=0s=3", "telecine=pattern=ab",
           "telecine=pattern=0", "shuffleframes=1 0 -1", "shuffleframes=5", "tile=2x2:overlap=1", "tile=3x3:nb_frames=4", "tile=0x2", "untile=3x3", "kerndeint", "doubleweave,yadif", "weave,yadif=deint=interlaced", "tinterlace=9", "bwdif=3",
           "framerate=ntsc", "tmix,framerate", "tmidequalizer=17", "tmix,tmidequalizer", "framestep=2,tmidequalizer",
           "format=yuv420p,tile=2x2:padding=1", "split[a][b];[a]tmedian[c];[b][c]hstack",
           "minterpolate", "minterpolate=fps=90001/3000:mi_mode=dup", "tmix,minterpolate=mi_mode=dup", "fieldhint", "fieldmatch", "fieldhint=#{HINTS}", "tmix,fieldmatch=combmatch=none",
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
CONTENT = [
    [["yuv420p", "yuv444p", "gbrp", "yuva420p"], [56, 64], 40, ["mpdecimate", "mpdecimate=max=2", "mpdecimate=max=-2", "mpdecimate=keep=2:frac=1", "mpdecimate=hi=200:lo=100:frac=0", "mpdecimate=hi=0:lo=0",
                                                                 "mpdecimate,hflip"]],
    [["yuv420p", "gbrp"], [56, 64], 40, ["mpdecimate,setpts=N/(FRAME_RATE*TB),tmix", "mpdecimate,lagfun"]],
    [["gray", "yuv420p", "yuv422p", "yuva444p"], [64, 96], 43, ["decimate", "decimate=2", "decimate=cycle=7:dupthresh=0", "decimate=4:100:0", "decimate=blockx=8:blocky=16:chroma=0", "decimate=scthresh=.5:dupthresh=.1",
                                                                 "decimate,negate"]],
    [["gray", "yuv420p"], [64, 96], 43, ["decimate,tmix", "decimate=3,lagfun=.7"]],
    [["yuv420p", "gbrp", "rgb24", "argb", "abgr", "rgba", "yuv444p", "gbrap"], [48, 40], 43, ["thumbnail=4", "thumbnail=n=10", "thumbnail=2,hflip"]],
    [["yuv420p", "gbrp", "rgb24"], [48, 40], 43, ["thumbnail=7,setpts=N/(FRAME_RATE*TB)",]],
    [["yuv420p",], [48, 40], 230, ["thumbnail",]],
].flat_map { |fs, size, n, cs| fs.product(cs).map { |f, c| [f, c, size, n] } }
TIMING = [1, Rational(25)].freeze  # of raw frames

def randoms(r)
  got = []
  chains = Integer(ENV.fetch("CHAINS", "80"))
  pick = ->(*a) { r.choice(a) }
  x = ->(a, b) { r.uniform(a, b).round(2) }
  chains.times do
    parity = pick.("tff", "bff", "auto")
    text = pick.(
      (n = r.randint(1, 7); "tmix=#{n}:#{Array.new(n) { x.(0.1, 2) }.join(' ')}"), "tmedian=#{r.randint(1, 3)}:percentile=#{x.(0, 1)}", "tblend=all_mode=#{pick.(*MODES)}:all_opacity=#{x.(0, 1)}",
      "amplify=#{r.randint(1, 4)}:#{x.(0, 9)}:#{x.(0, 60)}:#{x.(0, 9)}:#{x.(0, 40)}:#{x.(0, 40)}", "atadenoise=0a=#{x.(0.01, 0.3)}:0b=#{x.(0.01, 5)}:1a=#{x.(0.01, 0.3)}:s=#{r.randint(5, 11)}:a=#{pick.('p', 's')}",
      "dedot=lt=#{x.(0, 0.3)}:tl=#{x.(0, 0.3)}:tc=#{x.(0, 0.3)}:ct=#{x.(0, 0.1)}", "yadif=#{r.randint(0, 3)}:#{parity}", "bwdif=#{r.randint(0, 1)}:#{parity}", "w3fdif=#{r.randint(0, 1)}:#{r.randint(0, 1)}:#{parity}",
      "kerndeint=#{r.randint(0, 40)}:order=#{r.randint(0, 1)}:twoway=#{r.randint(0, 1)}", "telecine=#{pick.('t', 'b')}:#{r.randint(1, 999)}", "tinterlace=#{r.randint(0, 7)}",
      "interlace=#{pick.('tff', 'bff')}:#{r.randint(0, 2)}", "doubleweave", "separatefields")
    around = Array.new(2) { pick.("negate", "hflip", "avgblur=2", "crop=iw-4:ih-4:2:2", "scale=40:32", "median", "lut=val/2") }
    parts = r.random < 0.4 ? [around[0]] : []
    parts << text
    parts << around[1] if r.random < 0.4
    parts << pick.("tblend=all_mode=average", "tmedian", "framestep=2", "tile=2x1", "weave") if r.random < 0.3
    got << [pick.("gray", *P4, "gbrp"), parts.join(","), [2 * r.randint(4, 40), 4 * r.randint(3, 16)], r.randint(1, 12)]
  end
  # frames taken out, again or in another order, one after the other and before a filter over time
  chains.times do
    order = lambda do
      k = r.randint(2, 6)
      r.choice(["trim=start_frame=#{r.randint(0, 6)}:end_frame=#{r.randint(1, 14)}", "reverse", "tpad=#{r.randint(0, 3)}:#{r.randint(0, 3)}:start_mode=clone:stop_mode=clone",
                "loop=#{r.randint(1, 3)}:#{r.randint(1, 8)}:#{r.randint(0, 9)}", "random=#{r.randint(2, 9)}:#{r.randint(0, 2**32 - 1)}",
                "select='eq(mod(n,#{k}),#{r.randrange(k)})+lt(n,#{r.randint(0, 4)})'", "select='between(n,#{r.randint(0, 5)},#{r.randint(3, 12)})+not(mod(n,#{k}))'"])
    end
    parts = Array.new(r.randint(1, 3)) { order.() }
    parts << r.choice(["tmix", "yadif", "bwdif=1", "framestep=2", "tmedian", "tblend=all_mode=average", "negate", "hflip"]) if r.random < 0.5
    got << [r.choice(["gray", "yuv420p", "gbrp"]), parts.join(","), [2 * r.randint(8, 24), 4 * r.randint(3, 10)], r.randint(1, 24)]
  end
  got
end

# vision_ffmpeg's command of raw frames on stdin and stdout
def command(fmt, w, h, graph, option = "-vf", after = "")
  out = graph.end_with?("[out]") ? ["-map", "[out]"] : []
  # with several threads these two read rows of another width than the frame's, if the filter makes a new frame (6.1.1)
  # and chromakey starts anew behind the edge in each part,
  # and pseudocolor starts at a row of the other plane that is none of its own, unless the threads' parts are even
  out += ["-filter_threads", "1", "-filter_complex_threads", "1"] if graph.match?(/vibrance|colorlevels|pseudocolor|chromakey/)
  graph = graph.empty? ? [] : [option, graph]
  ["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", fmt, "-s", "#{w}x#{h}", "-i", "-", *graph, *out, *after.split, "-f", "rawvideo", "-"]
end

# Host.build that keeps what it makes in the folder of KEEP: the C compiler is most of the time of these tests.
module Kept
  def build(source, out, flags = V::Host::FLAGS)
    dir = ENV["KEEP"]
    cpu = File.foreach("/proc/cpuinfo").find { |x| x.start_with?("flags", "Features") }.to_s # -march=native
    key = File.join(dir, Digest::SHA256.hexdigest(Marshal.dump([source, flags, V::Host::FLAGS, ENV["CC"], cpu,
                                                                File.binread(File.expand_path("../../../scripts/uopgen/vision/host.rb", __dir__))])))
    unless File.exist?(key)
      super
      FileUtils.cp(out, "#{key}.#{Process.pid}")
      File.rename("#{key}.#{Process.pid}", key)
    end
    FileUtils.cp(key, out)
  end
end
if ENV["KEEP"] && !ENV["KEEP"].empty?
  FileUtils.mkdir_p(ENV["KEEP"])
  V::Host.singleton_class.prepend(Kept)
end

def standard?(model) = model.graph.nodes.all? { |n| ["", "ai.onnx"].include?(n.domain) }

# ONNX Runtime's results as [shape, bytes], without the batch dimensions, as Kernel#outputs has them. bytes: the model's, or
# those of the one with custom operators, whose inputs are the standard model's.
def by_ort(peer, bytes, model, shapes, images)
  inputs = model.graph.inputs.reject { |v| model.graph.initializers.key?(v.name) }
  feeds = inputs.zip(images).to_h { |v, x| [v.name, Peer::Array_.new("uint8", v.dims, x)] }
  # [1, 1, W, 3 or 4] is one row of colours if the image was, not a plane of 3 or 4 columns
  row = shapes.any? { |s| s.size == 3 && s[0] == 1 }
  peer.run(bytes, feeds).map do |v|
    [v.shape[1] == 1 && !(row && [3, 4].include?(v.shape[3])) ? v.shape[2..] : v.shape[1..], v.bytes]
  end
end

# -> nil if a random command has no model, else what is wrong ("": nothing)
def against(peer, like, i, fmt, graph, size, n, some)
  w, h = size
  cmd = command(fmt, w, h, graph, graph.include?(";") ? "-filter_complex" : "-vf", "-fps_mode passthrough")
  kind = graph.include?("fieldmatch") && i.odd? ? "telecined" : "video"
  frames = peer.video(kind, F::Frame.new(fmt, w, h).shape, n, i, repeats: graph.match?(/decimate|thumbnail/))
  pixels = ->(j) { frames[j].map { |a| [a.bytes, a.shape[0], a.shape[1], a.shape[2] || 1] } }
  begin
    models = { [] => F.to_model(cmd, like: like, timing: TIMING) }
    runs = F.groups(models[[]], n, pixels).to_a
  rescue V::Error => e
    return some ? nil : e.message
  end
  runs.each { |_, _, edges| models[edges] ||= F.to_model(cmd, like: like, edge: edges, timing: TIMING) }
  stdin = frames.flatten.map(&:bytes).join
  out, err, status = Open3.capture3("timeout", "60", FFMPEG, *cmd[1..], stdin_data: stdin, binmode: true)
  flags = RbConfig::CONFIG["host_cpu"] == "x86_64" ? BUILDS.values[i % 3] : V::Host::FLAGS
  kernels = models.transform_values { |m| V::Host.load(m, i % 3 + 1, flags) }
  custom = models.keys.to_h { |k| [k, F.to_model(cmd, like: like, edge: k, custom: true, timing: TIMING)] }
  return "custom operators" unless models.values.all? { |m| standard?(m) }

  window = F.window(models[[]])
  results = window[:after].size
  got = []
  kept = window[:state][0] # planes that go from each frame to the next
  inputs = kernels[[]].inputs
  state = inputs.last(kept).map { |s| "\0".b * s.inject(:*) }
  runs.each_with_index do |(numbers, count, edges), j|
    k = kernels[edges]
    x = numbers.flat_map { |t| frames[t].map(&:bytes) } + numbers.counted + state
    y = k.run(*x)
    if j < 2 || !edges.empty?
      want = k.outputs.zip(y)
      return "the code of run #{j} against ONNX Runtime" unless by_ort(peer, V::Onnx.serialize(models[edges]), models[edges], k.inputs, x) == want
      return "the code of run #{j} against custom operators" unless by_ort(peer, custom[edges], models[edges], k.inputs, x) == want
    end
    y, state = y[0, y.size - kept], y[y.size - kept..]
    got.concat(y[0, y.size / results * count])
  end
  got = got.join.b
  out = out.b
  if !status.success? || got != out
    differ = got.bytes.zip(out.bytes).count { |a, b| !b.nil? && a != b }
    return "#{got.bytesize} bytes against #{out.bytesize}, #{differ} differ #{err[-200..] || err}"
  end
  ""
end

# The cases in as many processes as there are processors, each with a peer of its own -> what `against` said of each.
def run_all(like, cases)
  jobs = Etc.nprocessors
  workers = Array.new(jobs) do |w|
    r, out = IO.pipe(binmode: true)
    pid = fork do
      r.close
      peer = Peer.new
      (w...cases.size).step(jobs) do |i|
        why = begin
          against(peer, like, i, *cases[i])
        rescue StandardError => e # so that one run tells of all the cases
          "#{e.class}: #{e.message}"
        end
        data = Marshal.dump([i, why])
        out.write([data.bytesize].pack("L<"), data)
        out.flush
      end
      peer.close
      out.close
      exit!(0)
    end
    out.close
    [pid, r]
  end
  said = Array.new(cases.size, "no answer: its process ended")
  workers.map do |pid, r|
    Thread.new do
      while (head = r.read(4))
        i, why = Marshal.load(r.read(head.unpack1("L<")))
        said[i] = why
      end
      Process.wait(pid)
    end
  end.each(&:join)
  said
end

def main
  $stdout.sync = true
  like = F.probe(FFMPEG)
  have = Open3.capture3(FFMPEG, "-hide_banner", "-filters")[0].split.to_set
  only = ENV["ONLY"]
  only = nil if only && only.empty?
  seed = Integer(ENV.fetch("SEED", "4"))
  maybe = randoms(PyRandom.new(seed)).map { |c| [*c, true] }
  cases = CASES.map { |f, c| [f, c, [56, 64], 12, false] } + CONTENT.map { |c| [*c, false] } + maybe
  left = cases.select { |c| V::Text.parse_graph(c[1]).any? { |chain| chain.any? { |f| !have.include?(f[0]) } } }
  cases = cases.reject { |c| left.include?(c) || only && !c[1].match?(Regexp.new(only)) }
  puts "#{left.size} commands have filters that this ffmpeg was built without" unless left.empty?

  total = bad = 0
  expect = lambda do |name, ok, why = ""|
    total += 1
    unless ok
      bad += 1
      puts "FAIL #{name[0, 400]} #{why}"
    end
  end
  refused = lambda do |name, &f|
    f.()
    expect.(name, false, "is accepted")
  rescue V::Error
    expect.(name, true)
  end
  no = 0
  cases.zip(run_all(like, cases)).each do |(fmt, graph, size, n, _), why|
    if why.nil?
      no += 1
    else
      expect.("#{fmt} #{size} #{n} frames #{graph}", why.empty?, why)
    end
  end
  puts "#{no} of #{maybe.size} random commands have no model"
  unless only
    REFUSED.each { |text| refused.("the filters #{text}") { F.to_model(command("gray", 56, 64, text), like: like, timing: TIMING) } }
    refused.("a scrolled parade of several components") do
      F.to_model(command("yuv444p", 56, 64, "thistogram=d=parade:slide=scroll"), like: like, timing: TIMING)
    end
    refused.("frames whose field order is not known") { F.filters("yadif", 56, 64, "gray", field: "?") }
    model = F.to_model(command("gray", 56, 64, "tile=2x2"), like: like)
    refused.("a rest of the video") { F.groups(model, 7).to_a }
  end
  puts "#{total - bad} of #{total} videos hold"
  bad == 0 ? 0 : 1
end

exit main if $PROGRAM_NAME == __FILE__
