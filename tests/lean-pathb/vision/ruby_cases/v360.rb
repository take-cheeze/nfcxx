# frozen_string_literal: true
# Cases of ../ruby_parity.rb for scripts/uopgen/vision/filters/v360.rb.
%w[e c3x2 c6x1 c1x6 flat dfisheye sg mercator ball fisheye cylindrical he].each do |kind|
  CASES << cmd("48x24", "gray", "v360=input=e:output=#{kind}:yaw=30:pitch=20:roll=10")
  CASES << cmd("48x48", "gray", "v360=input=#{kind}:output=e:yaw=-50:pitch=65:w=40:h=20")
end
%w[near cube lagrange9 sp16].each do |i|
  CASES << cmd("48x24", "gray", "v360=e:c3x2:interp=#{i}")
  CASES << cmd("48x32", "gray", "v360=c3x2:flat:interp=#{i}:yaw=100:pitch=-40:w=32:h=32:h_fov=100:v_fov=100")
  CASES << cmd("48x24", "gray", "v360=e:fisheye:interp=#{i}:pitch=80")
end
["v360=e:flat", "v360=e:c3x2:out_forder=frblud:out_frot=012301:fout_pad=2", "v360=c3x2:e:in_forder=frblud:in_frot=012301:in_pad=0.05",
 "v360=e:e:h_flip=1:v_flip=1:d_flip=1", "v360=e:e:ih_flip=1:iv_flip=1:h_offset=0.2:v_offset=-0.1", "v360=e:c3x2:in_trans=1",
 "v360=e:c3x2:out_trans=1", "v360=flat:sg:d_fov=120", "v360=fisheye:e:id_fov=200", "v360=e:e:in_stereo=sbs", "v360=e:e:in_stereo=tb",
 "v360=e:flat:rorder=rpy:yaw=20:pitch=30:roll=40"].each { |g| CASES << cmd("48x24", "yuv420p", g) }
CASES.concat([
  cmd("48x24", "gray", "v360=e:c3x2:out_stereo=sbs"), cmd("48x24", "gray", "v360=e:flat:w=10"),
  cmd("48x24", "gray", "v360=e:c3x2:out_forder=rrrrrr"), cmd("48x24", "gray", "v360=e:e:alpha_mask=1"), cmd("48x24", "gray", "v360=nope:e")
])
