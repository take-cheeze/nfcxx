# The filters of last.rb.
CURVE = File.join(__dir__, "curve1d.cube") unless defined?(CURVE)
[["rgb24", "lut1d"], ["gbrp", "lut1d=interp=nearest"], ["bgr24", "lut1d=interp=cosine"], ["rgb24", "lut1d=interp=cubic"],
 ["rgb24", "lut1d=interp=spline"], ["rgb24", "lut1d=file=#{CURVE}"], ["gbrp", "lut1d=file=#{CURVE}:interp=spline"],
 ["rgb24", "super2xsai"], ["bgr24", "super2xsai"], ["yuv420p", "pseudocolor=c0='val*val/255':c1=val:opacity=0.6"],
 ["yuv444p", "pseudocolor=c0=negval"], ["yuv420p", "pseudocolor=c0='if(gt(val,128),255,0)':c2=val/2:i=1"],
 ["gray", "pseudocolor=c0=val/2+20"], ["gbrp", "pseudocolor=index=2:c1=255-val:opacity=0.3"],
 ["yuv420p", "smartblur"], ["gray", "smartblur=lr=2.5:ls=-0.5:lt=8"], ["yuv422p", "smartblur=1.5:0.8:-10:cr=0.6:cs=0.4:ct=5"],
 ["yuv420p", "sab"], ["yuv444p", "sab=lr=2:lpfr=1.5:ls=20:cr=1:cpfr=0.5:cs=3"],
 # refusals
 ["rgb24", "lut1d=file=nosuch.cube"], ["rgb24", "lut1d=file=#{File.join(__dir__, 'small3d.cube')}"],
 ["yuv420p", "pseudocolor=preset=magma"], ["yuv420p", "pseudocolor=c0=val*"], ["yuv420p", "smartblur=lr=5"],
 ["yuv420p", "pseudocolor=c0=val*1000"]].each { |fmt, g| CASES << cmd("48x32", fmt, g) }
[["yuv420p", "split=3[a][b][c];[a][b][c]mergeplanes=0x001020:yuv444p"], ["yuv444p", "split[a][b];[a][b]mergeplanes=0x001102:yuv444p"],
 ["yuv444p", "mergeplanes=map0p=2:map2p=0:format=yuv444p"], ["gbrp", "split[a][b];[a][b]mergeplanes=map1s=1:map1p=2:format=gbrp"],
 ["yuv420p", "mergeplanes=0x000102:yuv420p"], ["yuv420p", "mergeplanes=0x000102:yuv444p"],
 ["rgb24", "split[a][b];[b]scale=8:8,format=rgb24[t];[a][t]haldclut"]].each { |fmt, g| CASES << cmd("48x32", fmt, g, "-filter_complex") }
%w[rgb24 bgr24 gbrp].product(["", "=interp=nearest", "=interp=prism"]).each do |fmt, how|
  CASES << cmd("48x32", fmt, "split[a][b];[b]scale=27:27,format=#{fmt}[t];[a][t]haldclut#{how}", "-filter_complex")
end
CASES << cmd("48x32", "rgb24", "haldclutsrc=level=4,format=rgb24[t];[0:v][t]haldclut=shortest=1:interp=trilinear", "-filter_complex")
