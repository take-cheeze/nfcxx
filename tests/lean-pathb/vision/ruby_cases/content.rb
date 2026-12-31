# The filters of scripts/vision_ffmpeg_time.py that are in content.rb.
[["gray", "tmix"], ["yuv420p", "tmix=frames=5:weights=1 2 3 2 1"], ["rgb24", "tmix=frames=4:scale=0.3"], ["yuv420p", "tmedian=radius=2"],
 ["gray", "tmedian=percentile=0.2:radius=3"], ["yuv420p", "tblend"], ["gray", "tblend=all_mode=difference"],
 ["yuv444p", "tblend=c0_mode=average:c1_expr='A+B-128':all_opacity=0.4"], ["yuv420p", "tlut2=c0='(x+y)/2':c1=x"],
 ["yuv420p", "dedot"], ["yuv422p", "dedot=m=dotcrawl:lt=0.3"], ["yuv444p", "dedot=m=rainbows:tc=0.1:ct=0.05"],
 ["yuv420p", "fieldmatch=combmatch=none"], ["yuv422p", "fieldmatch=combmatch=none:order=bff:field=top:mchroma=0:y0=4:y1=20"],
 ["yuv444p", "fieldmatch=combmatch=none:order=tff:field=bottom"], ["yuv420p", "tile=2x2:margin=2:padding=4:color=red"],
 ["rgb24", "tile=3x2:nb_frames=4:padding=2"], ["gray", "tile=layout=2x1"], ["yuva420p", "backgroundkey"],
 ["gbrap", "backgroundkey=threshold=0.5:similarity=0.2:blend=0.1"], ["rgb24", "photosensitivity"],
 ["bgr24", "photosensitivity=frames=2:threshold=0.5:skip=3:bypass=1"], ["yuv420p", "signalstats=out=brng"],
 ["yuv440p", "signalstats=out=tout:c=red"], ["yuv422p", "signalstats=out=vrep"],
 # refusals
 ["yuv420p", "tmix=frames=40"], ["yuv420p", "tmedian=radius=9"], ["yuv420p", "signalstats"], ["yuv420p", "fieldmatch"],
 ["yuv420p", "tile=2x2:nb_frames=3"], ["yuv420p", "tile=2x2:margin=1"], ["yuv420p", "zoompan=d=2:s=64x48"],
 ["yuv420p", "zoompan=d=1:z=in"]].each { |fmt, g| CASES << cmd("48x32", fmt, g) }
# The command line does not say the times of the frames, so these are refused; content_timing below compares what is made.
[["yuv420p", "zoompan=d=1:s=64x48"], ["yuv420p", "zoompan=z=1.5:x='iw/2-(iw/zoom/2)':y=3:d=1:s=qcif:fps=25"],
 ["gray", "zoompan=z=2:x=10:y=4:d=1:s=40x30"], ["gbrp", "zoompan=d=1:s=96x64:fps=30"]].each do |fmt, g|
  CASES << "ffmpeg -s 48x32 -pix_fmt #{fmt} -r 25 -f rawvideo -i in.yuv -vf \"#{g}\" out.yuv"
end
%w[rgb24 bgr24 rgba gbrp yuv444p gray].each do |fmt|
  extra = fmt == "gray" ? ":format=gray" : ""
  CASES << cmd("48x32", fmt, "split=3[s][a][b];[a]format=gray16le[x];[b]format=gray16le[y];[s][x][y]remap#{extra}", "-filter_complex")
end
CASES << "ffmpeg -s 48x32 -pix_fmt yuv444p -f rawvideo -i a.yuv -s 40x24 -pix_fmt gray16le -f rawvideo -i x.yuv " \
         "-s 40x24 -pix_fmt gray16le -f rawvideo -i y.yuv -filter_complex \"[0:v][1:v][2:v]remap=fill=green\" out.yuv"
# A sum of three terms and more: the parser once made a node that called itself.
CASES << cmd("48x32", "gray", "lut=val+10-val/4+3")
