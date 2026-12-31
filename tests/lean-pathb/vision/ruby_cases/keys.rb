# frozen_string_literal: true
# The cases of vision/filters/keys.rb.
%w[rgba bgra argb].each do |fmt|
  ["colorkey=red", "colorkey=0x808080:0.3:0.2", "colorhold=green:0.4", "colorhold=blue:0.2:0.5", "despill", "despill=blue:alpha=1:expand=0.3",
   "alphaextract,negate"].each { |g| CASES << cmd("48x32", fmt, g) }
end
%w[yuva420p yuva444p].each do |fmt|
  ["lumakey=0.5:0.1:0.2", "lumakey", "hsvkey=120:0.5:0.5", "hsvkey=-40:-0.3:-0.2:0.2:0.1", "hsvhold=30:0.2:0.3:0.3"].each do |g|
    CASES << cmd("48x32", fmt, g)
  end
end
CASES.concat([cmd("48x32", "yuv420p", "hsvhold"), cmd("48x32", "yuv422p", "hsvhold=200:0.4:0.6:0.1:0.3"),
              cmd("48x32", "rgba", "split[a][b];[b]alphaextract,negate[g];[a][g]alphamerge", "-filter_complex"),
              cmd("48x32", "gbrp", "colorkey=red")])
