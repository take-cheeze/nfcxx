# frozen_string_literal: true
# Cases of ../ruby_parity.rb for scripts/uopgen/vision/filters/colorspace.rb.
["iall=bt601-6-625:all=bt709", "iall=bt709:all=bt2020", "iall=bt709:all=smpte170m:fast=1", "iall=bt709:space=smpte170m:trc=bt709:primaries=bt709",
 "iall=bt601-6-525:all=bt709:range=pc", "iall=bt709:all=bt470m:wpadapt=vonkries", "iall=bt709:all=bt470bg:wpadapt=identity",
 "ispace=bt709:iprimaries=bt709:itrc=srgb:all=bt709"].each do |g|
  %w[yuv420p yuv422p yuv444p].each { |fmt| CASES << cmd("32x24", fmt, "colorspace=#{g}") }
end
["chromakey", "chromakey=green:0.2:0.1", "chromakey=color=0x808080:similarity=0.3:yuv=1", "chromakey=red:blend=0.5"].each do |g|
  %w[yuva420p yuva444p].each { |fmt| CASES << cmd("32x24", fmt, g) }
end
CASES.concat([
  cmd("32x24", "yuv420p", "colorspace=iall=bt709:all=bt2020:format=yuv444p"), cmd("32x24", "yuv420p", "colorspace=all=bt709"),
  cmd("31x24", "yuv444p", "colorspace=iall=bt709:all=smpte170m"), cmd("32x24", "yuv420p", "colorspace=iall=bt709:all=bt709:dither=fsb"),
  cmd("32x24", "yuv420p", "colorspace=iall=bt709:all=foo"), cmd("32x24", "yuva420p", "chromakey=similarity=2")
])
