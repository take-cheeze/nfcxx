# frozen_string_literal: true
# Cases of ../ruby_parity.rb for scripts/uopgen/vision/filters/time.rb.
%w[gray yuv420p yuv444p gbrp].each do |fmt|
  ["yadif", "yadif=1", "yadif=2:1", "bwdif", "bwdif=0:tff", "w3fdif", "w3fdif=filter=simple:mode=frame", "amplify=factor=3",
   "amplify=radius=3:planes=1", "tmidequalizer=radius=2", "atadenoise", "atadenoise=s=5:a=s", "deflicker", "deflicker=mode=hm:size=3",
   "deflicker=mode=qm", "phase=t", "phase=b", "weave", "doubleweave=bottom", "telecine", "telecine=pattern=2332:first_field=bottom",
   "detelecine", "framestep=3", "setpts=PTS-STARTPTS", "shuffleframes=1 0 2", "untile=2x2", "trim=start_frame=2:end_frame=9",
   "tpad=start=2:start_mode=clone", "loop=loop=2:size=3:start=1", "reverse", "random=seed=4:frames=8", "select='not(mod(n\\,3))'",
   "select='gt(n\\,3)'", "negate,reverse,select='between(n\\,2\\,7)'"].each { |g| CASES << cmd("64x48", fmt, g) }
end
["tinterlace", "tinterlace=drop_even", "tinterlace=drop_odd", "tinterlace=pad", "tinterlace=mode=4:flags=vlpf",
 "tinterlace=interleave_bottom:flags=cvlpf", "tinterlace=interlacex2", "tinterlace=mergex2", "interlace", "interlace=scan=bff:lowpass=complex",
 "interlace=lowpass=off"].each do |g|
  %w[gray yuv420p].each { |fmt| CASES << cmd("64x48", fmt, g) }
end
["fade", "fade=out:5:20", "fade=in:3:10:c=white", "fade=alpha=1"].each do |g|
  %w[yuv420p rgb24 yuva420p gbrp rgba].each { |fmt| CASES << cmd("64x48", fmt, g) }
end
["kerndeint", "kerndeint=map=1:order=1:twoway=1", "kerndeint=thresh=0"].each { |g| CASES << cmd("64x48", "yuv420p", g) }
["separatefields", "separatefields,weave", "mpdecimate", "mpdecimate=frac=0.5", "thumbnail=10"].each { |g| CASES << cmd("64x48", "yuv420p", g) }
CASES.concat([
  cmd("64x48", "rgb24", "mpdecimate"), cmd("64x48", "gray", "split[a][b];[a][b]interleave", "-filter_complex"),
  cmd("64x48", "gray", "split[a][b];[b]negate[c];[a][c]streamselect=map=1", "-filter_complex"),
  # refusals
  cmd("64x48", "gray", "yadif,reverse"), cmd("64x48", "gray", "negate,mpdecimate"), cmd("64x48", "gray", "mpdecimate,reverse"),
  cmd("64x48", "gray", "random"), cmd("64x48", "gray", "setpts=N/FRAME_RATE/TB"), cmd("64x48", "gray", "tpad=stop=-1"),
  cmd("64x48", "gray", "select='n'"), cmd("64x48", "gray", "fade=st=1"), cmd("64x48", "gray", "trim=start=1")
])
%w[yuv420p yuv444p].each do |fmt|
  ["fps=50", "fps=ntsc:round=down", "framerate=fps=50", "framerate=60:flags=0", "framerate=fps=100:scene=0:flags=0",
   "minterpolate=fps=50:mi_mode=blend", "minterpolate=fps=60:mi_mode=dup", "minterpolate=fps=40:mi_mode=blend:scd=none",
   "lagfun", "lagfun=decay=1", "lagfun=decay=0.999:planes=1", "lagfun=decay=0", "decimate", "decimate=cycle=3:blockx=16",
   "fieldhint=hint=#{__dir__}/hints.txt:mode=pattern"].each { |g| CASES << cmd("64x48", fmt, g) }
end
CASES.concat([
  cmd("64x48", "gray", "split[a][b];[a][b]freezeframes=first=2:last=5:replace=0", "-filter_complex"),
  "ffmpeg -s 64x48 -pix_fmt gray -i a.yuv -s 64x48 -pix_fmt gray -i b.yuv -filter_complex \"concat\" out.yuv",
  "ffmpeg -s 64x48 -pix_fmt yuv420p -i a.yuv -s 64x48 -pix_fmt yuv420p -i b.yuv -filter_complex \"freezeframes=1:3:2\" out.yuv",
  cmd("64x48", "gray", "split[a][b];[a][b]concat", "-filter_complex"), cmd("64x48", "gray", "fps=1/0"),
  cmd("64x48", "yuv420p", "framerate=fps=1000"), cmd("64x48", "gray", "lagfun=decay=0.9999999")
])
