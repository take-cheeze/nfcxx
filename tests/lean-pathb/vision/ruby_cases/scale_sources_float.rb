# scale, format conversion, the sources and the filters on float frames. Appends to CASES of ruby_parity.rb.
%w[gray yuv420p yuv422p yuv444p yuv440p gbrp rgb24 bgr24].each do |from|
  %w[gray yuv420p yuv444p gbrp rgb24 bgr24].each do |to|
    CASES << cmd("64x48", from, "format=#{to}") if from != to
    CASES << cmd("66x50", from, "scale=48:36:flags=bitexact+accurate_rnd,format=#{to}")
  end
end
%w[bicubic bilinear neighbor area gauss sinc lanczos spline experimental bicublin].each do |k|
  CASES << cmd("64x48", "yuv420p", "scale=40:30:flags=#{k}") << cmd("32x24", "gray", "scale=75:53:flags=#{k}")
  CASES << cmd("48x36", "rgb24", "scale=64:40:flags=#{k}+bitexact")
end
%w[rgba bgra argb abgr bgr0 gbrap yuva420p yuva444p].each do |f|
  CASES << cmd("64x48", "rgb24", "format=#{f}") << cmd("64x48", f, "format=rgb24")
  CASES << cmd("64x48", "gray", "format=#{f}") << cmd("64x48", f, "scale=32:24")
end
CASES.concat([
  cmd("64x48", "yuv420p", "scale=-1:24"), cmd("64x48", "yuv420p", "scale=iw/2:-2"), cmd("64x48", "yuv420p", "scale=w=40:h=40:force_original_aspect_ratio=decrease:force_divisible_by=4"),
  cmd("64x48", "yuv420p", "scale=40x30:in_range=full:out_range=limited"), cmd("64x48", "rgb24", "scale=out_color_matrix=bt709,format=yuv420p"),
  cmd("64x48", "yuv420p", "scale=in_color_matrix=bt709,format=rgb24"), cmd("64x48", "gray", "scale=32:24:flags=lanczos:param0=2,negate"),
  cmd("64x48", "yuv420p", "scale=0:0"), cmd("64x48", "yuv420p", "format=rgb24,hflip,format=yuv420p"),
  cmd("64x48", "yuv420p", "scale=w=32:h=24,format=gray"), "ffmpeg -i in.mp4 -s 320x240 -pix_fmt rgb24 -vf negate -f rawvideo out.rgb",
  "ffmpeg -s 64x48 -pix_fmt yuv420p -i in.yuv -s 32x24 -sws_flags lanczos -pix_fmt gray out.yuv",
  cmd("64x48", "yuv420p", "split[a][b];[a][b]scale2ref=w=iw/2:h=ih[c][d];[c][d]hstack", "-filter_complex"),
  cmd("64x48", "yuv420p", "scale=40:30:flags=fast_bilinear"), cmd("64x48", "yuv420p", "scale=interl=1"),
  cmd("64x48", "bgr24", "format=yuv420p"), cmd("64x48", "gray16le", "format=gray")
])
# sources alone
%w[color=c=red:s=64x48 color=c=0x336699@0.5:s=33x21].each do |src|
  %w[gray yuv420p yuv444p rgb24 bgr24 rgba gbrp yuva420p].each { |f| CASES << cmd("64x48", "gray", "#{src},format=#{f}", "-filter_complex").sub(/-s .*-i in.yuv/, "-i in.yuv") }
end
def src(graph, size = "64x48", fmt = "yuv420p") = "ffmpeg -s #{size} -pix_fmt #{fmt} -i in.yuv -filter_complex \"#{graph}\" out.yuv"
%w[smptebars smptehdbars pal75bars pal100bars].each do |n|
  %w[yuv420p yuv444p].each { |f| CASES << src("#{n}=s=128x72,format=#{f}") }
end
CASES.concat([
  src("rgbtestsrc=s=64x48,format=rgb24"), src("rgbtestsrc=s=50x40:complement=1,format=gbrp"), src("yuvtestsrc=s=64x48"),
  src("haldclutsrc=3,format=rgb24"), src("colorchart,format=gbrp"), src("colorchart=patch_size=8x8:preset=skintones"),
  src("zoneplate=s=64x48:k0=10:kx2=20:ky2=30:kxy=5:ku=40:kv=80"), src("color=s=64x48:d=2,format=gray,negate"),
  src("smptebars=s=64x48,format=yuv420p,scale=32:24,format=rgb24"), src("color=c=blue:s=64x48,format=yuv420p[a];[0:v][a]hstack=shortest=1"),
  src("color=c=blue:s=64x48,format=yuv420p[a];[0:v][a]hstack"), src("color=c=nosuch"), src("color=s=64x48"),
  src("color=s=0x0,format=gray"), src("zoneplate=kt=1"),
  # moving sources: their frames are drawn, inputs of the model
  src("testsrc=s=64x48,format=rgb24"), src("testsrc2=s=64x48,format=yuv420p"), src("testsrc2=s=64x48:alpha=128,format=rgba"),
  src("sierpinski=s=40x30:seed=3,format=rgb24"), src("gradients=s=40x30:seed=1:c0=red:c1=blue,format=rgba"),
  src("cellauto=seed=2:s=40x30,format=gray"), src("life=s=40x30:seed=2,format=gray"),
  src("life=s=40x30:seed=2:mold=10:life_color=green,format=rgb24"), src("mptestsrc"), src("allrgb,format=rgb24"),
  src("allyuv,format=yuv444p"), src("testsrc=s=64x48,format=rgb24,negate,format=yuv420p"),
  src("testsrc=s=64x48:r=25,format=rgb24[a];[0:v]format=rgb24[b];[a][b]hstack=shortest=1"),
  src("testsrc=s=64x48,format=rgb24,tblend"), src("cellauto=s=40x30,format=gray")
])
# float frames
["exposure=0.5:black=0.1", "colorchannelmixer=rr=0.5:rg=0.3:rb=0.2:br=1", "colorlevels=rimin=0.1:gimax=0.8:bomin=0.2",
 "tonemap=none", "tonemap=linear:param=2", "tonemap=clip", "tonemap=reinhard:param=0.3:peak=4", "tonemap=hable:desat=0",
 "tonemap=mobius:param=0.5", "tonemap=hable,colorchannelmixer=gg=0.5", "split[a][b];[b]exposure=1[c];[a][c]multiply=scale=2",
 "exposure=1,hflip", "tonemap=gamma", "null"].each do |g|
  CASES << cmd("33x17", "gbrpf32le", g, g.include?("[") ? "-filter_complex" : "-vf")
end
CASES << cmd("64x48", "gbrp", "exposure=1") << cmd("64x48", "gbrpf32le", "format=rgb24")
