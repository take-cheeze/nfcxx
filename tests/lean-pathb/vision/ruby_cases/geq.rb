# frozen_string_literal: true
# Cases of ../ruby_parity.rb for scripts/uopgen/vision/filters/geq.rb.
["lum='p(X,Y)'", "lum='255-lum(X,Y)'", "lum='p(W-X,Y)':cb='cb(X,H-Y)'", "lum='X*Y/10'", "lum='128+100*sin(X/8)*cos(Y/8)'",
 "lum='p(X+2.5,Y-1.25)'", "lum='(p(X-1,Y)+p(X+1,Y))/2'", "lum='p(X,Y)*gauss((X-W/2)/W*3)'", "lum='if(gt(X,W/2),p(X,Y),255-p(X,Y))'",
 "lum='clip(p(X,Y)*2-64,0,255)':interpolation=nearest", "lum='abs(p(X,Y)-p(X,Y-1))'", "lum='max(p(X,Y),p(Y,X))'",
 "lum='sqrt(p(X,Y)*255)'", "lum='floor(p(X,Y)/32)*32+mod(X,8)'", "lum='round(p(X,Y)/3)*sgn(X-20)'", "lum='between(p(X,Y),64,192)*255'",
 "lum='lerp(p(X,Y),p(X+1,Y),0.5)'", "lum='eq(mod(X+Y,2),0)*p(X,Y)'", "lum='bitand(p(X,Y),240)'", "lum='hypot(X,Y)*3'",
 "lum='p(X+sin(Y/4)*3,Y)'"].each do |g|
  %w[gray yuv420p].each { |fmt| CASES << cmd("32x24", fmt, "geq=#{g.gsub(',', '\\,')}") }
end
CASES.concat([
  cmd("32x24", "gbrp", "geq=r='p(X\\,Y)':g='255-p(X\\,Y)':b='r(X\\,Y)'"),
  cmd("32x24", "gray", "geq=lum='log(p(X\\,Y))'"), cmd("32x24", "gray", "geq=lum='sin((p(X\\,Y)+p(X+1\\,Y))/2)'"),
  cmd("32x24", "gbrp", "geq=lum='p(X\\,Y)'"), cmd("32x24", "gray", "geq=r=1")
])
