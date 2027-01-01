#!/usr/bin/env ruby
# frozen_string_literal: true
# Ffmpeg commands with files, run by scripts/uopgen/vision/run.rb and by ffmpeg alone: the output files must say the same.
# Also the runner's own refusals and command line, the models of define.rb and cli.rb, and cv.rb against OpenCV. ONNX Runtime
# and OpenCV are reached through peer.rb.
# FFMPEG=PATH is the ffmpeg to compare with; VISION_ONNX=PATH for the compiler.
require "open3"
require "tmpdir"
require "etc"
require_relative "peer"
require_relative "../../../scripts/uopgen/vision/run"
require_relative "../../../scripts/uopgen/vision/cv"

V = UopGen::Vision
CV = V::OpenCV
FFMPEG = ENV.fetch("FFMPEG", "ffmpeg")
RUBY = File.expand_path("../../../scripts/uopgen/vision", __dir__)
HINTS = File.join(__dir__, "hints.txt")
BT709 = "-colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv"
SOURCES = {
    "hd.mp4" => "-f lavfi -i testsrc2=s=320x180:r=30000/1001 -f lavfi -i sine=440 -t 1 -c:v libx264 -bf 2 #{BT709} -c:a aac -metadata title=Hello",
    "sd.mkv" => "-f lavfi -i testsrc2=s=176x144:r=25 -t 1 -c:v ffv1 -pix_fmt yuv420p -vf setsar=12/11",
    "full.mkv" => "-f lavfi -i testsrc2=s=160x120:r=50 -t 1 -c:v ffv1 -pix_fmt yuv420p -color_range pc",
    "rgb.mkv" => "-f lavfi -i testsrc=s=161x121:r=10 -t 1 -c:v ffv1 -pix_fmt gbrp",
    "float.raw" => "-f lavfi -i testsrc=s=161x121:r=10 -t 1 -vf format=gbrpf32le -c:v rawvideo -f rawvideo",
    "vfr.mkv" => "-f lavfi -i testsrc2=s=160x120:r=25 -t 1 -vf setpts=PTS+gt(N\\,5)*3/25/TB -fps_mode passthrough -c:v ffv1 -pix_fmt yuv420p",
    "alpha.mkv" => "-f lavfi -i testsrc=s=160x120:r=10 -t 1 -vf format=rgba,colorkey=red:.4:.2 -c:v ffv1 -pix_fmt bgra", "yuva.mkv" => "-f lavfi -i testsrc2=s=160x120:r=10 -t 1 -c:v ffv1 -pix_fmt yuva420p",
    "dup.mkv" => "-f lavfi -i testsrc2=s=160x120:r=10 -t 4 -vf fps=50 -c:v ffv1 -pix_fmt yuv420p",
    # for graphs of several videos: another one of the size of sd.mkv, and longer; one picture; sound alone
    "other.mkv" => "-f lavfi -i testsrc=s=176x144:r=25 -t 1.4 -c:v ffv1 -pix_fmt yuv420p -vf setsar=12/11", "logo.mkv" => "-f lavfi -i testsrc=s=40x30:r=25 -frames:v 1 -c:v ffv1 -pix_fmt yuva420p",
    # the maps of remap, one that moves and one that stands still; some of their places are outside of sd.mkv
    "mapx.mkv" => "-f lavfi -i nullsrc=s=120x90:r=25 -t 0.6 -vf format=gray16le,geq=lum='mod(X*2+Y+5*N\\,200)' -c:v ffv1 -pix_fmt gray16le",
    "mapy.mkv" => "-f lavfi -i nullsrc=s=120x90:r=25 -frames:v 1 -vf format=gray16le,geq=lum='Y*7/4+X/16' -c:v ffv1 -pix_fmt gray16le",
    "tone.mka" => "-f lavfi -i sine=880 -t 1.2 -c:a aac",
    "tele.mkv" => "-f lavfi -i testsrc2=s=176x144:r=20 -t 1 -vf telecine -c:v ffv1 -pix_fmt yuv420p",
    "field.mkv" => "-f lavfi -i testsrc2=s=160x120:r=25 -t 1 -c:v ffv1 -pix_fmt yuv420p -vf setfield=bff -field_order bb",
}
COMMANDS = [
    "-i hd.mp4 -vf unsharp,scale=160:90 -c:v libx264 -crf 18 OUT.mp4", "-i hd.mp4 -vf hflip -c:v ffv1 -c:a copy OUT.mkv", "-i hd.mp4 -vf scale=200:-2,format=yuv444p -c:v ffv1 -an OUT.mkv",
    "-i hd.mp4 -vf format=gbrp,curves=vintage -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf format=gbrp,colorbalance=rs=.2 -pix_fmt yuv420p -c:v libx264 -preset veryfast OUT.mp4",
    "-i hd.mp4 -vf eq=contrast=1.2 -t 0.5 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf avgblur=3 -frames:v 7 -c:v ffv1 -an OUT.mkv", "-i hd.mp4 -s 100x80 -c:v ffv1 OUT.mkv",
    "-i hd.mp4 -vf scale=640:480,pixscope=x=.2:y=.7 -frames:v 5 -c:v ffv1 -an OUT.mkv",
    "-i hd.mp4 -filter_complex split[a][b];[b]scale=iw/2:ih/2,negate[c];[a][c]overlay=W-w:H-h -c:v libx264 OUT.mp4",
    "-i sd.mkv -vf crop=100:80,transpose=1 -c:v libx264 OUT.mp4", "-i sd.mkv -vf pad=200:160:-1:-1:navy -c:v ffv1 OUT.mkv", "-i sd.mkv -vf scale=80:60 -c:v rawvideo OUT.avi",
    "-i full.mkv -vf scale=80:60 -c:v ffv1 OUT.mkv", "-i full.mkv -vf boxblur -c:v ffv1 OUT.mkv", "-i full.mkv -vf format=gbrp -c:v ffv1 OUT.mkv",
    "-i rgb.mkv -vf vibrance=1 -c:v ffv1 OUT.mkv", "-f rawvideo -pix_fmt gbrpf32le -s 161x121 -i float.raw -vf exposure=1,tonemap=hable -c:v rawvideo -f rawvideo OUT.raw", "-i rgb.mkv -vf crop=160:120,negate,format=gbrp -c:v ffv1 OUT.mkv",
    # with alpha
    "-i alpha.mkv -vf colorkey=blue:.3:.1,hflip -c:v ffv1 OUT.mkv", "-i alpha.mkv -vf despill,hqx=2 -c:v ffv1 OUT.mkv", "-i alpha.mkv -vf crop=100:80,format=yuv420p,delogo=20:20:30:20 -c:v ffv1 OUT.mkv",
    "-i yuva.mkv -vf lumakey=.4:.2:.1 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf format=rgba,colorhold=red:.4 -c:v ffv1 -pix_fmt bgra OUT.mkv", "-i hd.mp4 -vf format=rgb24,lut3d,format=yuv420p -c:v ffv1 OUT.mkv",
    # over time
    "-i hd.mp4 -vf yadif -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf yadif=1 -c:v libx264 OUT.mp4", "-i sd.mkv -vf bwdif -c:v ffv1 OUT.mkv", "-i sd.mkv -vf w3fdif,scale=80:60 -c:v ffv1 OUT.mkv",
    "-i hd.mp4 -vf tmix=5 -c:v libx264 OUT.mp4", "-i sd.mkv -vf tmedian=2 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf atadenoise -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf dedot -t 0.5 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf tblend=all_mode=difference -c:v ffv1 OUT.mkv", "-i rgb.mkv -vf crop=160:120,format=gbrp,tlut2=c0=(x+y)/2 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf amplify -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf framestep=3 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf shuffleframes=1|0 -c:v ffv1 -an OUT.mkv",
    "-i sd.mkv -vf tile=5x1 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf tile=5x5 -frames:v 1 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf interlace -c:v ffv1 OUT.mkv",
    "-i hd.mp4 -vf tinterlace=merge -c:v ffv1 OUT.mkv", "-i sd.mkv -vf separatefields -c:v ffv1 OUT.mkv", "-i sd.mkv -vf weave -c:v ffv1 OUT.mkv", "-i sd.mkv -vf doubleweave -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf phase=t,hflip -c:v ffv1 OUT.mkv", "-i sd.mkv -vf kerndeint -c:v ffv1 OUT.mkv", "-i sd.mkv -vf estdif -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf estdif=rslope=3:interp=6p -t 0.3 -c:v ffv1 -an OUT.mkv", "-i sd.mkv -i other.mkv -filter_complex hysteresis=threshold=90 -c:v ffv1 OUT.mkv", "-i field.mkv -vf yadif=parity=bff -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf trim=start_frame=5:end_frame=17 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf trim=start_frame=7,hflip -c:v ffv1 -an OUT.mkv", "-i sd.mkv -vf reverse -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf trim=start_frame=3,reverse,trim=start_frame=2:end_frame=12 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf tpad=start=4:stop=6:start_mode=clone:stop_mode=clone -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf loop=loop=3:size=5:start=4,tmix -c:v ffv1 OUT.mkv", "-i sd.mkv -vf random=frames=8:seed=3 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf tpad=stop=3:stop_mode=clone,trim=start_frame=20,yadif -c:v ffv1 OUT.mkv",
    "-i hd.mp4 -vf fade=t=in:st=0:d=0.5 -c:v ffv1 -an OUT.mkv", "-i hd.mp4 -vf fade=t=out:st=0.33:d=0.4 -c:v ffv1 -an OUT.mkv", "-i sd.mkv -vf fade=in:st=0.1:d=0.5,fade=out:st=0.7:d=0.2 -c:v ffv1 OUT.mkv",
    "-i hd.mp4 -vf fade=in:5:10,fade=out:20:8 -c:v ffv1 -an OUT.mkv", "-i sd.mkv -vf fade=in:s=3:d=0.5 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf fade=in:st=0.37:n=7 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf trim=start_frame=4,fade=in:0:5 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf fade=in:0:5,tmix -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf tmidequalizer=3 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf bilateral=sigmaS=5:sigmaR=.2 -c:v ffv1 -an OUT.mkv", "-i sd.mkv -vf dblur=angle=60:radius=9 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf deblock=alpha=.3:beta=.2:gamma=.2:delta=.2 -c:v ffv1 -an OUT.mkv", "-i sd.mkv -vf framerate=fps=60 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf framerate=fps=60000/1001 -c:v ffv1 -an OUT.mkv", "-i hd.mp4 -vf fps=10 -c:v ffv1 -an OUT.mkv", "-i hd.mp4 -vf fps=60,hflip -c:v libx264 OUT.mp4", "-i sd.mkv -vf fps=30000/1001 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf fps=7:round=up -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf fps=fps=12.5:round=down,tmix -c:v ffv1 OUT.mkv", "-i sd.mkv -vf fps=40:eof_action=pass -c:v ffv1 OUT.mkv", "-i sd.mkv -vf fps=film,fade=out:3:9 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf deflicker -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf deflicker=s=8:m=qm -c:v libx264 OUT.mp4",
    "-i sd.mkv -vf trim=start_frame=5:end_frame=20,setpts=PTS-STARTPTS -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf trim=start_frame=7,setpts=PTS-STARTPTS,hflip -c:v ffv1 -an OUT.mkv",
    "-i sd.mkv -vf select=not(mod(n\\,3)),setpts=N/FRAME_RATE/TB -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf select=gt(n\\,4),setpts=N/FRAME_RATE/TB -c:v libx264 -an OUT.mp4",
    "-i sd.mkv -vf trim=start_frame=4,setpts=PTS -c:v ffv1 OUT.mkv", "-i sd.mkv -vf trim=start_frame=4,setpts=PTS-STARTPTS,trim=start_frame=2 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf select=lt(n\\,9),setpts=N/FRAME_RATE/TB,fade=in:0:5 -c:v ffv1 OUT.mkv",
    # from frame to frame
    "-i hd.mp4 -vf lagfun -c:v ffv1 -an OUT.mkv", "-i sd.mkv -vf lagfun=decay=.99:planes=1,hflip -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf tmix,lagfun=.8 -c:v libx264 OUT.mp4",
    "-i hd.mp4 -vf hqdn3d -c:v libx264 OUT.mp4", "-i sd.mkv -vf hqdn3d=8:6:12:9,hflip -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf split[a][b];[a][b]freezeframes=first=5:last=15:replace=3 -c:v ffv1 OUT.mkv",
    # frames kept by what is in them
    "-i dup.mkv -vf decimate -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf decimate=cycle=3,hflip -c:v libx264 OUT.mp4", "-i dup.mkv -vf decimate=4,tmix -c:v ffv1 OUT.mkv",
    "-i dup.mkv -vf mpdecimate,setpts=N/FRAME_RATE/TB -c:v ffv1 -an OUT.mkv", "-i dup.mkv -vf mpdecimate=keep=1,setpts=N/FRAME_RATE/TB,negate -c:v ffv1 -an OUT.mkv",
    # several inputs
    "-i sd.mkv -i other.mkv -filter_complex blend=all_mode=difference -c:v ffv1 OUT.mkv", "-i other.mkv -i sd.mkv -filter_complex hstack -c:v libx264 OUT.mp4",
    "-i sd.mkv -i other.mkv -filter_complex blend=all_mode=average:shortest=1 -c:v ffv1 OUT.mkv", "-i hd.mp4 -i logo.mkv -filter_complex [0:v][1:v]overlay=W-w-8:8 -c:v ffv1 OUT.mkv",
    "-i hd.mp4 -i hd.mp4 -filter_complex [1:v]hflip[b];[0:v][b]vstack,scale=160:180 -c:v libx264 -c:a copy OUT.mp4", "-i sd.mkv -i tone.mka -vf hflip -c:v ffv1 OUT.mkv",
    "-i sd.mkv -i other.mkv -filter_complex [0:v]format=yuv444p[a];[1:v]format=yuv444p[b];[a][b]xfade=transition=wiperight:duration=0.4:offset=0.3 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -i other.mkv -filter_complex [0:v]format=gbrp[a];[1:v]format=gbrp[b];[a][b]xfade=smoothleft:offset=0.1:duration=0.5,format=yuv420p -c:v libx264 OUT.mp4",
    "-i sd.mkv -i other.mkv -filter_complex [0:v]format=gbrp[a];[1:v]format=gbrp[b];[a][b]xfade=hblur:offset=0.1:duration=0.3,format=yuv420p -c:v libx264 OUT.mp4",
    "-i sd.mkv -i other.mkv -filter_complex [0:v]format=yuv444p[a];[1:v]format=yuv444p[b];[a][b]xfade=fadeslow:offset=0.3:duration=0.3 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -i other.mkv -filter_complex [0:v][1:v]concat=n=2:v=1:a=0 -c:v ffv1 OUT.mkv", "-i hd.mp4 -i hd.mp4 -filter_complex [0:v][1:v]concat -c:v ffv1 OUT.mkv",
    "-i sd.mkv -i other.mkv -filter_complex [0:v][1:v]freezeframes=first=5:last=15:replace=30 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -i mapx.mkv -i mapy.mkv -filter_complex [0:v]format=yuv444p[a];[a][1:v][2:v]remap=fill=orange -c:v ffv1 OUT.mkv",
    "-i sd.mkv -i mapx.mkv -i mapy.mkv -filter_complex [0:v]format=rgb24[a];[a][1:v][2:v]remap -c:v ffv1 -pix_fmt bgr0 OUT.mkv",
    "-i sd.mkv -i mapx.mkv -i mapy.mkv -filter_complex [0:v]format=gray[a];[a][1:v][2:v]remap=format=gray:fill=white -c:v ffv1 OUT.mkv",
    "-i sd.mkv -i other.mkv -filter_complex streamselect=map=1 -c:v ffv1 OUT.mkv",
    "-i other.mkv -i sd.mkv -filter_complex [1:v][0:v]scale2ref=iw/4:ih/4[a][b];[a]format=yuv420p[c];[b][c]overlay=8:8 -c:v ffv1 OUT.mkv",
    "-i dup.mkv -vf thumbnail=12,setpts=N/FRAME_RATE/TB -c:v ffv1 -an OUT.mkv", "-i dup.mkv -vf thumbnail -frames:v 1 OUT.png", "-i hd.mp4 -vf thumbnail=10,scale=80:45 -frames:v 1 OUT.png",
    # whole frames and fields back out of a telecine, and a histogram's column for each frame. Both write their frames again, so a
    # filter behind them reads them at once: without one, ffmpeg's encoder may see a later state at the end of the video
    "-i tele.mkv -vf detelecine,negate -c:v ffv1 OUT.mkv", "-i sd.mkv -vf detelecine=bottom:32,hflip -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf thistogram=w=64,negate -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf thistogram=slide=scroll:d=overlay,negate -c:v libx264 OUT.mp4",
    "-i sd.mkv -vf format=gbrp,thistogram=w=12:slide=frame:d=parade,hflip -c:v ffv1 OUT.mkv",
    # between the frames, and fields of the frames around
    "-i sd.mkv -vf minterpolate=fps=40:mi_mode=blend:scd_threshold=2 -c:v ffv1 OUT.mkv", "-i hd.mp4 -vf minterpolate=fps=60000/1001:mi_mode=dup -c:v ffv1 -an OUT.mkv",
    # a source (vision/filters/sources.rb) and the video
    "-i sd.mkv -filter_complex color=c=red@0.4:s=60x40,format=yuva420p[c];[0:v][c]overlay=8:8:shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex smptebars=s=176x144,format=yuv420p[c];[c][0:v]hstack=shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex smptehdbars=s=200x160,format=yuv420p[c];[c][0:v]overlay=12:8:shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex color=gray:s=176x144,format=yuv420p[c];[c]fade=out:0:9[f];[0:v][f]overlay=shortest=1 -c:v ffv1 OUT.mkv",
    "-i rgb.mkv -filter_complex haldclutsrc=4:r=10,format=gbrp[h];[0:v]format=gbrp[v];[v][h]haldclut=shortest=1 -c:v ffv1 OUT.mkv",
    # a source that moves (vision/filters/moving.rb) and the video: each frame goes with the source's frame of its number
    "-i sd.mkv -filter_complex testsrc2=s=88x72:alpha=160,format=yuva420p[c];[0:v][c]overlay=8:8:shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex testsrc=s=176x144:n=2,format=yuv420p[c];[c][0:v]hstack=shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex cellauto=s=176x144:seed=4,format=gray,format=yuv420p[c];[0:v][c]blend=all_mode=screen:shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex life=s=88x72:seed=4:mold=20:mold_color=blue,format=rgb24,format=yuv420p[c];[0:v][c]overlay=4:4:shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex gradients=s=176x144:c0=red:c1=blue:seed=1:speed=0.1,format=rgba,format=yuv420p[c];[0:v][c]vstack=shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -filter_complex sierpinski=s=176x144:seed=2:type=triangle,format=rgb24,format=yuv420p[c];[0:v][c]blend=all_mode=difference:shortest=1 -c:v ffv1 OUT.mkv",
    "-i sd.mkv -vf fieldhint=hint=#{HINTS}:mode=pattern -c:v ffv1 OUT.mkv", "-i tele.mkv -vf fieldmatch=order=tff:combmatch=none,realtime=speed=50,cue -c:v ffv1 OUT.mkv",
]
# filters that measure: the lines that ffmpeg prints of them, by each filter, must be those that run.rb prints
MEASURED = "psnr identity msad ssim blackdetect bbox cropdetect scdet freezedetect vmafmotion corr idet siti blurdetect blockdetect blackframe vif".split()
# ffmpeg first makes a graph once without frames, and these filters say so when they are freed
EMPTY = Regexp.union(/\[(?:Parsed_)?idet\S* @ [^\]]*\] [^\n]*(?:Neither: +0 Top: +0 Bottom: +0|TFF: +0 BFF: +0 Progressive: +0 Undetermined: +0)\n/,
                     /\[(?:Parsed_)?siti\S* @ [^\]]*\] SITI Summary:\nTotal frames: 0\n(?m:.*?)Temporal Information:\n(?m:.*?)Min: [^\n]*\n/)
STATS = [*MEASURED[0, 4].map { |m| "-i sd.mkv -i other.mkv -lavfi #{m}" }, "-i sd.mkv -i other.mkv -lavfi psnr=shortest=1",
         "-i rgb.mkv -i rgb.mkv -lavfi [0]split[a][b];[b]boxblur=2[c];[a][c]ssim", "-i sd.mkv -vf split[a][b];[b]avgblur=3[c];[a][c]msad",
         "-i hd.mp4 -vf scdet=t=0", "-i dup.mkv -vf freezedetect=d=0.05", "-i sd.mkv -vf blackdetect=d=0:pix_th=0.4:pic_th=0.1",
         "-i hd.mp4 -vf bbox=min_val=80", "-i hd.mp4 -vf cropdetect=limit=60:round=2:skip=0:reset=9", "-i full.mkv -vf vmafmotion",
         "-i sd.mkv -vf boxblur,bbox=100,scdet=1,cropdetect=skip=1",
         "-i sd.mkv -i other.mkv -lavfi corr", "-i rgb.mkv -i rgb.mkv -lavfi [0]split[a][b];[b]boxblur=2[c];[a][c]corr",
         "-i sd.mkv -i other.mkv -lavfi vif", "-i hd.mp4 -i hd.mp4 -lavfi [0]split[a][b];[b]avgblur=3[c];[a][c]vif",
         "-i tele.mkv -vf idet", "-i field.mkv -vf format=gray,idet=intl_thres=1:prog_thres=1:rep_thres=1", "-i hd.mp4 -vf idet",
         "-i sd.mkv -vf siti=print_summary=1", "-i full.mkv -vf siti=print_summary=1", "-i hd.mp4 -vf blurdetect",
         "-i sd.mkv -vf blurdetect=high=0.05:low=0.01:radius=3:block_width=32:block_height=16:block_pct=30", "-i rgb.mkv -vf blockdetect=planes=7",
         "-i hd.mp4 -vf blockdetect=period_min=2:period_max=9", "-i hd.mp4 -vf blackframe=amount=10:threshold=90", "-i sd.mkv -vf boxblur,blackframe=0:64"]
STATS_REFUSED = ["-i sd.mkv -vf bbox -frames:v 3", "-i sd.mkv -vf tmix,bbox", "-i sd.mkv -vf bbox,framestep=2", "-i sd.mkv -vf scdet=sc_pass=1",
                 "-i sd.mkv -vf cropdetect=mode=mvedges", "-i sd.mkv -i other.mkv -lavfi [0]bbox[a];[a][1]psnr",
                 "-i sd.mkv -vf idet=analyze_interlaced_flag=2", "-i sd.mkv -vf blurdetect=planes=7", "-i sd.mkv -vf tmix,idet", "-i sd.mkv -vf idet,yadif"]
REFUSED = ["-i sd.mkv -filter_complex color,format=yuv420p -c:v ffv1 OUT.mkv", "-i sd.mkv -filter_complex color=r=10,format=yuv420p[c];[0:v][c]overlay=shortest=1 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf trim=start_frame=3,fade=st=1 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf yadif=1,lagfun -c:v ffv1 OUT.mkv", "-i sd.mkv -vf lagfun,framestep=2 -c:v ffv1 OUT.mkv", "-i dup.mkv -vf mpdecimate -c:v ffv1 OUT.mkv", "-i dup.mkv -vf thumbnail -c:v ffv1 OUT.mkv", "-i dup.mkv -vf decimate,setpts=N/FRAME_RATE/TB -c:v ffv1 OUT.mkv", "-i sd.mkv -vf select=not(mod(n\\,3)) -c:v ffv1 OUT.mkv", "-i sd.mkv -vf split[a][b];[a][b]interleave -c:v ffv1 OUT.mkv", "-i sd.mkv -vf delogo=20:20:30:20 -c:v ffv1 OUT.mkv", "-i sd.mkv -vf telecine -c:v ffv1 OUT.mkv", "-i sd.mkv -vf untile=2x2 -c:v ffv1 OUT.mkv", "-i field.mkv -vf yadif -c:v ffv1 OUT.mkv", "-i sd.mkv -vf tinterlace=6 -c:v ffv1 OUT.mkv", "-i rgb.mkv -vf crop=160:120,negate -c:v libx264 OUT.mp4", "-i hd.mp4 -vf hflip -c:v mjpeg -pix_fmt yuvj420p OUT.avi", "-i vfr.mkv -vf hflip OUT.mkv", "-i hd.mp4 -vf hflip -r 10 OUT.mkv", "-ss 1 -i hd.mp4 -vf hflip OUT.mkv", "-i none.mp4 -vf hflip OUT.mkv",
           "-i sd.mkv -i hd.mp4 -filter_complex vstack -c:v ffv1 OUT.mkv", "-i sd.mkv -i other.mkv -filter_complex overlay=eof_action=pass -c:v ffv1 OUT.mkv",
           "-i sd.mkv -i other.mkv -filter_complex [0:v]tmix[a];[a][1:v]hstack -c:v ffv1 OUT.mkv", "-i sd.mkv -i other.mkv -filter_complex [0:v][1:v]xfade -c:v ffv1 OUT.mkv",
           "-i sd.mkv -i other.mkv -filter_complex framepack=sbs -c:v ffv1 OUT.mkv",
           "-i sd.mkv -i other.mkv -filter_complex testsrc=s=176x144,format=yuv420p[c];[0:v][1:v]hstack[h];[c][h]vstack=shortest=1 -c:v ffv1 OUT.mkv"]

def ff(*args)
  out, err, status = Open3.capture3(FFMPEG, "-hide_banner", "-nostdin", *args)
  raise V::Error, err.scrub[-800..] || err.scrub unless status.success?

  [out, err.scrub.gsub(/\r\n?/, "\n")]
end

def ruby(script, *args) = Open3.capture3("ruby", File.join(RUBY, script), *args) # not -W0: run.rb prints with warn

def said_of(err) = err.scrub[-900..] || err.scrub

# The frames of all streams with their times, and what ffmpeg says of the streams, without their bit rates.
def seen(path)
  return [File.binread(path), []] if path.end_with?(".raw") # no file says what is in it

  lines = ff("-i", path, "-f", "null", "-")[1].split("Output #0")[0].lines(chomp: true)
                                             .select { |s| s.include?("Stream #") || s.include?("title") }
                                             .map { |s| s.gsub(/, \d+ kb\/s/, "") }
  [ff("-v", "error", "-i", path, "-map", "0", "-f", "framemd5", "-")[0], lines]
end

def pooled(list)
  todo = Thread::Queue.new
  list.each_with_index { |x, i| todo << [x, i] }
  todo.close
  got = []
  Array.new(Etc.nprocessors) do
    Thread.new do
      while (x, i = todo.pop)
        got[i] = yield(x, i)
      end
    end
  end.each(&:join)
  got
end

def command_file(text, i)
  ff("-v", "error", *text.gsub("OUT", "want#{i}").split)
  _, err, status = ruby("run.rb", "--threads", "2", "-v", "--", FFMPEG, *text.gsub("OUT", "got#{i}").split)
  return said_of(err) unless status.success?

  frames = err[/^(\d+) frames in /, 1].to_i
  out = text.split.last.sub("OUT", "")
  want = seen("want#{i}#{out}")
  got = seen("got#{i}#{out}")
  return "" if want == got && frames > 0

  differ = want.zip(got).flat_map do |w, g|
    w, g = [w, g].map { |v| v.is_a?(String) ? v.lines(chomp: true) : v }
    w.zip(g).reject { |a, b| a == b }.map { |a, b| "\n  #{a.inspect[0, 200]}\n  #{b.inspect[0, 200]}" }
  end
  differ.empty? ? "other frames" : differ.join[0, 900]
rescue V::Error => e
  e.message
end

LINE = /\A\[(?:Parsed_)?([a-z]+)(?:_\d+)? @ [^\]]*\] (.*)/

def printed(lines)
  found = lines.filter_map do |s|
    m = LINE.match(s)
    [m[1], m[2].rstrip] if m && MEASURED.include?(m[1]) && !m[2].start_with?("master and", "not matching")
  end
  found.sort_by.with_index { |x, i| [x[0], i] }
end

def measured(text)
  said = ff("-v", "info", *text.split, "-f", "null", "-")[1].gsub(EMPTY, "")
  want = printed(said.lines(chomp: true))
  job = V::Job.new([FFMPEG, *text.split, "-f", "null", "-"])
  job.run(2)
  got = printed(job.said.flat_map { |s| s.lines(chomp: true) })
  # what is said in several lines must be there as a whole
  theirs = said.gsub(/\[(?:Parsed_)?([a-z]+)(?:_\d+)? @ [^\]]*\] /, "[\\1] ")
  lines = job.said.map { |s| s.gsub(/\[(\w+) @ vision\] /, "[\\1] ") }.select { |s| s.include?("\n") && !theirs.include?(s) }
  unless want == got && !want.empty? && lines.empty?
    differ = want.zip(got).reject { |a, b| a == b }.map { |a, b| "\n  #{a}\n  #{b}" }.join[0, 900].to_s
    return differ.empty? ? "#{want.size} and #{got.size} lines" : differ
  end

  # the command line prints the same lines
  _, err, status = ruby("run.rb", "--", FFMPEG, *text.split, "-f", "null", "-")
  status.success? && err == job.said.map { |s| "#{s}\n" }.join ? "" : "run.rb says: #{said_of(err)}"
rescue V::Error => e
  e.message
end

# Refused when the job is made, and by the command line.
def refused(args)
  V::Job.new([FFMPEG, *args])
  "is accepted"
rescue V::Error
  _, err, status = ruby("run.rb", "--", FFMPEG, *args)
  !status.success? && err.start_with?("run.rb:") ? "" : "run.rb accepts it #{said_of(err)}"
end

# --- the models of define.rb and cli.rb, run in ONNX Runtime

def fed(model, rng)
  V::Define.parsed(model).then do |m|
    m.graph.inputs.reject { |v| m.graph.initializers.key?(v.name) }.to_h do |v|
      [v.name, Peer::Array_.new("uint8", v.dims, rng.bytes(v.dims.inject(:*)))]
    end
  end
end

def models(peer)
  out = []
  rng = Random.new(3)
  made = lambda do |name, script, *args|
    path = "m#{out.size}-#{name.hash.abs}.onnx"
    _, err, status = ruby(script, "-o", path, *args)
    raise V::Error, "#{name}: #{said_of(err)}" unless status.success?

    path
  end
  # want: a model file; each of the others must give what it gives, on the same images
  same = lambda do |name, want, others|
    feeds = fed(File.binread(want), rng)
    images = peer.run(File.binread(want), feeds)
    others.each do |how, path|
      got = peer.run(File.binread(path), feeds)
      out << ["#{how} #{name}", got == images ? "" : "other pixels"]
    end
  end
  [["negate"], ["negate", "hflip", "vflip"], ["cv.gaussian 5", "threshold binary 100 255", "transpose"],
   ["crop 2 4 20 30", "border reflect101 1 2 3 4"]].each do |fs|
    name = fs.join(" | ")
    plain = made.("build #{name}", "define.rb", "48 64", *fs)
    custom = made.("custom #{name}", "define.rb", "--custom", "48 64", *fs)
    lowered = made.("lower #{name}", "define.rb", "--lower", custom)
    defined = made.("define #{name}", "define.rb", "--define", custom)
    out << ["build #{name} is standard", standard?(plain) ? "" : "custom operators"]
    out << ["--lower #{name} is standard", standard?(lowered) ? "" : "custom operators"]
    out << ["--custom #{name} has custom operators", standard?(custom) ? "none" : ""]
    same.(name, plain, { "--custom" => custom, "--lower" => lowered, "--define" => defined })
  end
  cmd = "ffmpeg -s 64x48 -pix_fmt yuv420p -i a -vf yadif,scale=32:24 out"
  plain = made.("command", "cli.rb", cmd)
  custom = made.("command --custom", "cli.rb", "--custom", cmd)
  lowered = made.("--lower of it", "define.rb", "--lower", custom)
  same.("command", plain, { "--custom" => custom, "--lower" => lowered })
  out
rescue V::Error, Peer::Error => e
  out << ["models", e.message]
end

def standard?(path)
  m = UopGen::OnnxModel.parse(File.binread(path))
  m.graph.nodes.all? { |n| ["", "ai.onnx"].include?(n.domain) }
end

# --- cv.rb: its models in ONNX Runtime and its compiled code against OpenCV

CV_SHAPES = { "motion" => [[67, 53], [67, 53]], "outputs" => [[67, 53]], "skin" => [[66, 52, 3]], "small" => [[66, 52, 3]],
              "cut" => [[67, 53]] }.freeze

CV_FUNCTIONS = {
  "motion" => ->(a, b) { CV.threshold(CV.absdiff(CV.GaussianBlur(a, [5, 5], 0), CV.blur(b, [3, 3])), 25, 255, CV::THRESH_BINARY)[1] },
  "outputs" => ->(a) { [CV.erode(a, nil), CV.add(a, 40)] },
  "skin" => ->(a) { CV.morphologyEx(CV.inRange(CV.cvtColor(a, CV::COLOR_BGR2HSV), [0, 40, 60], [25, 180, 255]), CV::MORPH_OPEN, nil) },
  "small" => ->(a) { CV.resize(CV.cvtColor(a, CV::COLOR_BGR2GRAY), [24, 31]) },
  "cut" => ->(a) { CV.copyMakeBorder(a[3...40, (-1..0).step(-1)], 1, 2, 3, 4, CV::BORDER_REFLECT_101) }
}.freeze

# The same functions with cv2.
def by_cv2(peer, name, images)
  one = ->(fn, *args) { peer.cv(fn, *args)[0] }
  a, b = images
  case name
  when "motion"
    diff = one.("absdiff", one.("GaussianBlur", a, [5, 5], 0), one.("blur", b, [3, 3]))
    [peer.cv("threshold", diff, 25, 255, "cv2.THRESH_BINARY")[1]]
  when "outputs" then [one.("erode", a, nil), one.("add", a, 40)]
  when "skin"
    mask = one.("inRange", one.("cvtColor", a, "cv2.COLOR_BGR2HSV"), [0, 40, 60], [25, 180, 255])
    [one.("morphologyEx", mask, "cv2.MORPH_OPEN", nil)]
  when "small" then [one.("resize", one.("cvtColor", a, "cv2.COLOR_BGR2GRAY"), [24, 31])]
  else
    h, w = a.shape
    cut = Peer::Array_.new("uint8", [37, w], (3...40).map { |y| a.bytes.byteslice(y * w, w).reverse }.join)
    raise "cut: an image of #{h} rows" if h < 40

    [one.("copyMakeBorder", cut, 1, 2, 3, 4, "cv2.BORDER_REFLECT_101")]
  end
end

def opencv(peer)
  rng = Random.new(5)
  CV_SHAPES.flat_map do |name, shapes|
    images = shapes.map { |s| Peer::Array_.new("uint8", s, rng.bytes(s.inject(:*))) }
    want = by_cv2(peer, name, images).map(&:bytes).join
    f = CV_FUNCTIONS[name]
    out = [false, true].map do |custom|
      model = CV.trace(f, *shapes, custom: custom)
      parsed = V::Define.parsed(model)
      feeds = parsed.graph.inputs.reject { |v| parsed.graph.initializers.key?(v.name) }.zip(images)
                    .to_h { |v, x| [v.name, Peer::Array_.new("uint8", v.dims, x.bytes)] }
      got = peer.run(model.b, feeds).map(&:bytes).join
      ["cv2 #{name} #{custom ? 'custom' : 'lowered'}", got == want ? "" : "other pixels than OpenCV's"]
    end
    got = CV.jit(f).call(*images.zip(shapes).flat_map { |x, s| [x.bytes, s] }).join
    out << ["cv2 #{name} jit", got == want ? "" : "other pixels than OpenCV's"]
  rescue V::Error, Peer::Error => e
    [["cv2 #{name}", e.message]]
  end
end

def main
  $stdout.sync = true
  encoders = ff("-encoders")[0]
  unless ["libx264", "ffv1", " aac "].all? { |e| encoders.include?(e) }
    puts "this ffmpeg lacks an encoder"
    return 77
  end
  bad = total = 0
  count = lambda do |results|
    results.each do |name, why|
      total += 1
      next if why.empty?

      bad += 1
      puts "FAIL #{name}: #{why}"
    end
  end
  peer = Peer.new
  Dir.mktmpdir do |d|
    Dir.chdir(d) do
      SOURCES.each { |name, how| ff("-v", "error", *how.split, name) }
      count.(COMMANDS.zip(pooled(COMMANDS) { |text, i| command_file(text, i) }))
      count.(STATS.map { |text| [text, measured(text)] })
      count.(STATS_REFUSED.map { |text| [text, refused([*text.split, "-f", "null", "-"])] })
      count.(REFUSED.map { |text| [text, refused(text.split)] })
    end
    n = total
    puts "#{n - bad} of #{n} commands with files hold"
    Dir.chdir(d) do
      count.(models(peer))
      count.(opencv(peer))
    end
    puts "#{total - bad} of #{total} hold with the models of define.rb and cli.rb and with cv.rb against OpenCV"
  end
  bad == 0 ? 0 : 1
end

exit main if $PROGRAM_NAME == __FILE__
