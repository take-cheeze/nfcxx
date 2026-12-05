# Comparable#clamp of an Integer, a Float and a String (mrbbc_core_more): two bounds, a Range, and nil for no bound.
# CRuby's value (clamp_values.want): the pinned mruby has no clamp
r = []
r << 5.clamp(1, 3) << 0.clamp(1, 3) << 2.clamp(1, 3) << 3.clamp(3, 3)
r << 2.5.clamp(1, 2) << 0.5.clamp(1.0, 2.0) << 1.5.clamp(1, 2) << 7.clamp(1.5, 2.5) << 1.clamp(1.0, 2)
r << 5.clamp(1..3) << 0.clamp(1..3) << 5.clamp(1..) << 5.clamp(..3) << -5.clamp(..3)
r << 5.clamp(nil, 3) << 5.clamp(1, nil) << 5.clamp(1...) 
r << "m".clamp("a", "f") << "b".clamp("c", "x") << "dog".clamp("cat", "emu")
limit = "250"
r << limit.to_i.clamp(1, 100) << "x".to_i.clamp(1, 100)
r
