# Stack objects in the main program (stk_blocks' main): its news and the results of the operator and producer calls it makes
# are stack sites as a method's are, while it makes no closure. Each case lets the open world see one some other way (a
# global, an Array, a constant, a class body run between the loops, a method redefined at the top level, alias) and the
# values and identities seen later must be the ones it had. Run it with MRBBC_GC_THRESHOLD=1 too.
class V
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end

  def +(o) = V.new(@x + o.x, @y + o.y)
  def scale(k) = V.new(@x * k, @y * k)
  def dot(o) = @x * o.x + @y * o.y

  def to_s
    "(#{@x},#{@y})"
  end
end

out = []
s = 0
d = V.new(2, 4)
acc = V.new(0, 0)
keep = []
i = 0
while i < 5
  a = V.new(i, 1)
  b = a + d
  c = b.scale(2)
  s += b.dot(a) + c.x
  acc = acc + V.new(i, 1)
  keep << b if i == 1
  $g = c if i == 2
  i += 1
end
out << s << acc.to_s << keep.map(&:to_s) << $g.to_s

# a class body between the loops redefines the operator to keep its operands
class V
  alias plus +
  def +(o)
    ($kept ||= []) << self
    plus(o)
  end
end

i = 0
while i < 3
  a = V.new(i, i)
  b = a + d
  s += b.x
  i += 1
end
out << s << $kept.map(&:to_s) << $kept[0].equal?($kept[1])

R = V.new(7, 7) + d
out << R.to_s
out
