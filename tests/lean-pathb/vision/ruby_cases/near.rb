# frozen_string_literal: true
# The cases of vision/filters/near.rb.
%w[gray yuv420p gbrp].each do |fmt|
  ["erosion", "dilation=coordinates=90", "erosion=threshold0=10", "inflate", "deflate=threshold0=7", "prewitt", "sobel=scale=2", "roberts",
   "scharr", "kirsch", "cas=0.5", "pixelize=8:6", "pixelize=5:5:max", "pixelize=16:16:min", "removegrain=1:1:1", "removegrain=4:6:9"
  ].each { |g| CASES << cmd("48x32", fmt, g) }
end
[2, 5, 7, 8, 10, 11, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24].each { |m| CASES << cmd("48x32", "gray", "removegrain=#{m}") }
CASES.concat([cmd("48x32", "gray", "sobel=delta=-1"), cmd("2x2", "gray", "removegrain=1")])
