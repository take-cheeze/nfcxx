# true, false and nil with & | ^; a Struct (and an Array holding one) as a Hash key compares its members; Float() of an
# out-of-range literal is Infinity. The .want is CRuby's (the pinned mruby tool has no Struct)
Pt = Struct.new(:x, :y)
r = []
r << (true ^ false) << (true ^ nil) << (false ^ 1) << (nil ^ true) << (true & 3) << (false | nil) << (nil & true) << (true | false)
h = { Pt.new(1, 2) => :a, [Pt.new(3, "s"), 4] => :b }
r << h[Pt.new(1, 2)] << h[[Pt.new(3, "s"), 4]] << h[Pt.new(2, 1)] << h.key?(Pt.new(1, 2)) << [Pt.new(1, 2), Pt.new(1, 2)].uniq.size
r << Float("1e999") << Float("-1e400") << Float("1e-400")
r
