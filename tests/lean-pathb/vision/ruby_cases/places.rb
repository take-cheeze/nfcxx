# frozen_string_literal: true
# The cases of vision/filters/places.rb.
%w[gray yuv420p yuv444p gbrp].each do |fmt|
  ["pad=w=64:h=48:x=8:y=4:color=red", "pad=iw+10:ih+6:-1:-1", "fillborders=4:4:4:4", "fillborders=4:2:2:4:mode=mirror",
   "fillborders=4:4:2:2:reflect", "fillborders=4:4:2:2:wrap", "fillborders=4:4:2:2:fixed:color=blue", "fillborders=4:6:2:4:fade:color=white",
   "scroll=hpos=0.3:vpos=0.4", "swaprect=10:8:0:0:20:16", "shuffleplanes=0:0:0", "extractplanes=y", "field=bottom", "il=l=d:c=i",
   "il=ls=1", "pp=lb/li", "pp=md|y", "pp=fd", "pp=ci", "pp=l5"].each { |g| CASES << cmd("48x32", fmt, g) }
end
%w[yuv420p yuv444p].each do |fmt|
  ["chromashift=cbh=3:crv=-2", "chromashift=cbh=5:edge=wrap", "drawbox=4:6:20:10:red@0.5:t=3", "drawbox=color=invert",
   "drawbox=t=fill", "drawgrid=w=12:h=8:c=blue@0.3", "swapuv", "extractplanes=u+v[a][b];[a][b]vstack", "il=c=interleave"
  ].each { |g| CASES << cmd("48x32", fmt, g, g.include?("[") ? "-filter_complex" : "-vf") }
end
CASES.concat([cmd("48x32", "gbrp", "rgbashift=rh=2:bv=-3"), cmd("48x32", "rgb24", "drawbox=2:2:10:10:green@0.7"),
              cmd("48x32", "bgr24", "drawgrid=w=10:h=10"), cmd("48x32", "gray", "fieldorder=bff", "-field_order tt -vf"),
              cmd("48x32", "gray", "setfield=tff,fieldorder=bff"), cmd("48x32", "gbrp", "setfield=bff,fieldorder=tff"),
              cmd("48x32", "gray", "shufflepixels=seed=42:width=7"), cmd("48x32", "gbrp", "shufflepixels=inverse:vertical:height=8:seed=3"),
              cmd("48x32", "gray", "shufflepixels"), cmd("48x32", "yuv420p", "fieldorder"), cmd("48x32", "gray", "pad=10:10"),
              cmd("48x32", "gray", "fillborders=40:40"), cmd("48x32", "gbrp", "swaprect=30:20:0:0:4:4")])
