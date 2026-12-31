# frozen_string_literal: true
# The cases of vision/filters/several.rb. Two inputs are two halves of one by split.
two = ->(g, fmt = "yuv420p", size = "48x32") { CASES << cmd(size, fmt, "split[a][b];[b]negate[n];[a][n]#{g}", "-filter_complex") }
three = ->(g, fmt = "yuv444p") { CASES << cmd("48x32", fmt, "split=3[a][b][c];[b]negate[n];[c]hflip[m];[a][n][m]#{g}", "-filter_complex") }
%w[gray yuv444p gbrp].each do |fmt|
  ["xstack=inputs=2:layout=0_0|w0_0", "overlay=4:6:format=#{fmt == 'gbrp' ? 'gbrp' : 'yuv420'}", "blend=all_mode=difference",
   "blend=all_mode=glow:all_opacity=0.4", "blend=all_expr=(A+B)/2", "lut2=c0=(x+y)/2", "mix=weights=1 3", "framepack=sbs",
   "framepack=lines", "framepack=columns", "premultiply", "unpremultiply", "limitdiff=threshold=0.05"].each { |g| two.(g, fmt) }
end
%w[normal addition multiply screen softdifference geometric hardoverlay bleach overlay softlight burn].each do |m|
  two.("blend=all_mode=#{m}:all_opacity=#{m == 'normal' ? 0.3 : 1}")
end
["xstack=grid=2x1", "xstack=inputs=2:layout=0_0|w0_h0:fill=red", "overlay=x=W/4:y=-4"].each { |g| two.(g) }
%w[maskedmin maskedmax maskedmerge].each { |g| three.(g) }
["maskedclamp=undershoot=3:overshoot=5", "xmedian=inputs=3", "mix=inputs=3:weights=1 2 1:scale=0.25"].each { |g| three.(g) }
three.("limitdiff=reference=1:planes=1")
three.("xmedian=inputs=3:percentile=0.9", "gray")
two.("maskedthreshold=threshold=20")
two.("maskedthreshold=mode=diff:planes=1")
two.("xmedian=inputs=2")
%w[premultiply unpremultiply overlay=4:6].each { |g| two.(g, "yuv420p") }
two.("overlay=4:6:format=yuv444", "yuv444p")
CASES << cmd("48x32", "gray", "split=4[a][b][c][d];[a][b][c][d]threshold", "-filter_complex")
