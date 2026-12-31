# frozen_string_literal: true
# Cases of ../ruby_parity.rb for scripts/uopgen/vision/filters/warp.rb.
%w[gray yuv420p yuv444p gbrp].each do |fmt|
  ["rotate=0.3", "rotate=PI/2", "rotate=PI/7:ow=rotw(a):oh=roth(a):bilinear=0:fillcolor=red", "shear=shx=0.2:shy=-0.1",
   "shear=shx=-0.3:interp=nearest:c=white", "lenscorrection=k1=-0.2:k2=0.05", "lenscorrection=cx=0.4:k1=0.3:i=bilinear:fc=blue",
   "perspective=x0=3:y0=2:x1=W-5:y1=0:x2=0:y2=H:x3=W:y3=H-4", "perspective=x0=3:y0=2:x1=W-5:interpolation=cubic:sense=destination",
   "deband", "deband=range=-8:direction=-2:blur=0:1thr=0.1", "gradfun", "gradfun=strength=4:radius=8"].each { |g| CASES << cmd("64x48", fmt, g) }
end
["noise=alls=20:all_flags=u", "noise=c0s=30:c0f=p+a", "noise=alls=12:allf=p", "noise=all_seed=7:c0s=50"].each do |g|
  %w[gray yuv420p].each { |fmt| CASES << cmd("64x48", fmt, g) }
end
["vignette=dither=0", "vignette=PI/3:20:10:mode=backward:dither=0"].each do |g|
  %w[gray yuv420p rgb24].each { |fmt| CASES << cmd("64x48", fmt, g) }
end
CASES.concat([
  cmd("64x48", "gbrp", "deband=coupling=1"), cmd("64x48", "gray", "perms,fifo,negate"),
  cmd("64x48", "gray", "split[a][b];[b]hflip,split[c][d];[a][c][d]displace", "-filter_complex"),
  cmd("64x48", "yuv444p", "split=3[a][b][c];[a][b][c]displace=edge=mirror", "-filter_complex"),
  cmd("64x48", "yuv420p", "split=3[a][b][c];[a][b][c]displace=edge=wrap", "-filter_complex"),
  cmd("64x48", "gray", "split=3[a][b][c];[a][b][c]displace=edge=blank", "-filter_complex"),
  cmd("32x24", "gray", "split[a][b];[a][b]varblur=max_r=5", "-filter_complex"),
  cmd("64x48", "gray", "guided=radius=2"), cmd("64x48", "yuv420p", "guided=radius=8:mode=fast:planes=7"),
  cmd("64x48", "gray", "split[a][b];[a][b]guided=radius=2:guidance=on", "-filter_complex"),
  # refusals
  cmd("64x48", "gray", "vignette"), cmd("64x48", "gray", "noise=alls=10:allf=t"), cmd("64x48", "gray", "gradfun=strength=40"),
  cmd("64x48", "rgb24", "deband"), cmd("64x48", "gray", "rotate=t"), cmd("64x48", "gray", "guided=radius=20")
])
