# frozen_string_literal: true
# The cases of vision/filters/colour.rb.
%w[gbrp rgb24 bgr24].each do |fmt|
  ["colorlevels=rimin=0.1:gimax=0.8:bomin=0.2:bomax=0.7", "curves=preset=vintage", "curves=preset=cross_process:interp=pchip",
   "curves=r='0/0.1 0.5/0.6 1/1':g='0/0 1/1':m='0/0 0.3/0.2 0.7/0.9 1/1'", "curves=all='0.2/0.9':interp=pchip",
   "curves=preset=darker", "colorchannelmixer=rr=0.5:rg=0.4:gb=-0.3:bb=1.5", "colorbalance=rs=0.3:gm=-0.4:bh=0.5",
   "vibrance=intensity=0.7:rbal=2", "vibrance=intensity=-1:alternate=1", "colorcontrast=rc=0.4:gm=-0.2:by=0.1:rcw=1:gmw=0.5:pl=0.6",
   "colortemperature=3000:mix=0.8:pl=0.5", "colortemperature=12000"].each { |g| CASES << cmd("40x30", fmt, g) }
end
%w[rgb24 bgr24].each do |fmt|
  ["huesaturation=hue=30:saturation=0.4", "huesaturation=hue=-60:intensity=0.2:lightness=1", "huesaturation=hue=90:colors=r+g:strength=2",
   "selectivecolor=reds=.1 .2 -.3 .1:blues=0 0 0.5:whites=0.1:neutrals=-.2 0 0 .1", "selectivecolor=correction_method=relative:greens=.5 0 0 0.2:blacks=0 .3"
  ].each { |g| CASES << cmd("40x30", fmt, g) }
end
%w[yuv420p yuv422p yuv444p].each do |fmt|
  ["hue=h=60:s=1.5", "hue=b=2", "hue=H=PI/3:b=-1", "colormatrix=bt601:bt709", "colormatrix=src=bt709:dst=fcc",
   "colorcorrect=rl=0.2:bh=-0.3:saturation=1.4", "colorize=hue=200:saturation=0.7:lightness=0.4:mix=0.6", "colorize=saturation=0",
   "chromahold=red:0.1:0.2", "chromahold=color=0x30ff40:similarity=0.05", "chromahold=yuv=1:similarity=0.2"
  ].each { |g| CASES << cmd("40x30", fmt, g) }
end
CASES.concat([cmd("40x30", "gbrp", "colorlevels=rimin=-0.5"), cmd("40x30", "gbrp", "curves=psfile=x"), cmd("40x30", "gbrp", "curves=m='1/1 0/0'"),
              cmd("40x30", "yuv420p", "hue=h=1:H=2"), cmd("40x31", "yuv420p", "colormatrix=bt601:bt709"), cmd("40x30", "gray", "hue=1")])
