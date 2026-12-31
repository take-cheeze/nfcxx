# The filters of scripts/vision_ffmpeg_key.py but those of keys.rb.
CUBE = File.join(__dir__, "small3d.cube") unless defined?(CUBE)
[["rgba", "epx=n=2"], ["rgba", "epx"], ["bgra", "hqx=2"], ["bgra", "hqx"], ["bgra", "hqx=n=4"], ["bgr0", "xbr=2"], ["bgr0", "xbr"],
 ["bgr0", "xbr=n=4"], ["yuv420p", "monochrome"], ["yuva444p", "monochrome=cb=0.3:cr=-0.2:size=2:high=0.5"], ["yuv420p", "chromanr"],
 ["yuv444p", "chromanr=thres=40:sizew=3:sizeh=2:stepw=2:distance=euclidean"], ["yuv422p", "chromanr=sizew=4:steph=2"],
 ["yuv420p", "yaepblur"], ["yuva420p", "yaepblur=r=5:p=15:s=1000"], ["gray", "edgedetect"], ["gray", "edgedetect=mode=colormix:high=0.2"],
 ["yuv420p", "edgedetect=mode=canny:planes=y+v"], ["gbrp", "edgedetect=mode=canny:planes=r+b"], ["yuv420p", "maskfun"],
 ["gray", "maskfun=low=40:high=200:sum=1:fill=300"], ["gbrap", "maskfun=planes=5:sum=300:low=30:high=30"], ["rgb24", "normalize"],
 ["rgba", "normalize=blackpt=navy:whitept=0xf0e0d0:independence=0.4:strength=0.8"], ["gbrp", "normalize=strength=0"],
 ["yuv420p", "delogo=x=5:y=7:w=12:h=9"], ["gray", "delogo=x=2:y=2:w=20:h=1:show=1"], ["yuv420p", "stereo3d=sbsl:abr"],
 ["rgb24", "stereo3d"], ["rgb24", "stereo3d=abl:agmc"], ["yuv444p", "stereo3d=sbsr:ml"], ["yuv420p", "stereo3d=abl:irl"],
 ["yuv420p", "stereo3d=irl:sbsl"], ["rgba", "stereo3d=icl:chr"], ["rgb24", "stereo3d=irr:mr"], ["yuv420p", "stereo3d=sbsl:sbsl"],
 ["rgb24", "stereo3d=sbs2l:icr"],
 ["rgb24", "lut3d"], ["gbrp", "lut3d=interp=nearest"], ["rgb24", "lut3d=interp=trilinear"], ["rgba", "lut3d=interp=pyramid"],
 ["bgr24", "lut3d=interp=prism"], ["rgb24", "lut3d=file=#{CUBE}"], ["gbrap", "lut3d=file=#{CUBE}:interp=trilinear"],
 # refusals
 ["yuv420p", "delogo"], ["rgb24", "stereo3d=irl:chl"], ["gray", "edgedetect=low=0.9:high=0.1"], ["yuv420p", "edgedetect"],
 ["yuv420p", "chromanr=thres=100:threy=50"], ["yuv420p", "yaepblur=r=200"], ["rgb24", "lut3d=file=nosuch.cube"],
 ["rgb24", "lut3d=file=x.3dl"]].each { |fmt, g| CASES << cmd("48x32", fmt, g) }
["erode", "dilate", "open", "close", "gradient", "tophat", "blackhat"].each do |mode|
  CASES << cmd("48x32", "gray", "split[a][b];[b]crop=5:5:3:3[e];[a][e]morpho=#{mode}", "-filter_complex")
end
CASES << cmd("48x32", "yuv420p", "split[a][b];[b]crop=6:4:2:2[e];[a][e]morpho=dilate:planes=3", "-filter_complex")
CASES << cmd("48x32", "gray", "split[a][b];[a][b]morpho", "-filter_complex")
