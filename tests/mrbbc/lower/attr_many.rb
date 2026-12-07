class AttrMany
  attr_accessor :a1, :a2, :a3, :a4, :a5, :a6, :a7, :a8, :a9, :a10, :a11, :a12, :a13, :a14, :a15, :a16
end
o = AttrMany.new
o.a1 = 10
o.a15 = 20
o.a16 = 12
[o.a1, o.a15, o.a16, o.a2, o.a1 + o.a15 + o.a16]
