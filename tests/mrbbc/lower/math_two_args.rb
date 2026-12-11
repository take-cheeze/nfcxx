# Math.atan2 and Math.hypot of Integers and Floats
r = [Math.atan2(1, 1) * 4, Math.atan2(0, -1), Math.atan2(-1.0, 0), Math.hypot(3, 4), Math.hypot(-5.0, 12)]
r << (begin; Math.atan2("a", 1); rescue TypeError; :type; end)
r.map { |x| x.is_a?(Float) ? x.round(10) : x }
