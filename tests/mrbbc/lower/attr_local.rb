class B
  m = :p
  attr_accessor m, :s
  q = :r
  attr_writer q
  def t = [@p, @s]
end
o = B.new
o.p = 3
o.s = 4
o.r = 5
[o.p, o.s, o.t]
