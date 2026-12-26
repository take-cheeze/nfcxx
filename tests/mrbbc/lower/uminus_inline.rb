# -x in place for a small integer (not the least, whose negation is a big one), Math's functions by name, an Array that
# grows from empty, and a reader or writer on an instance of a class with no subclass (class_is_leaf) and of one with.
class Leaf
  attr_accessor :v
  def initialize(v) = @v = v
end

class Base
  attr_accessor :v
  def initialize(v) = @v = v
end

class Kid < Base
  def initialize(v)
    @first = 0
    super
  end
end

class Game
  def neg(x) = -x
  def flip(a) = -a.v
  def bump(a) = (a.v = a.v + 1)
  def pick(flag) = flag ? Leaf.new(1) : Leaf.new(2)
  def any(flag) = flag ? Base.new(1) : Kid.new(2)
  def leaf_v(flag) = (o = pick(flag); o.v = o.v + 10; o.v)
  def base_v(flag) = (o = any(flag); o.v = o.v + 10; o.v)
end

g = Game.new
least = -(1 << 62)
p g.neg(5), g.neg(-7), g.neg(0), g.neg(least), g.neg(-least), g.neg(1 << 70), g.neg(2.5), (g.neg(nil) rescue "raised"), (g.neg("s") rescue "raised")
p g.flip(Leaf.new(3)), g.flip(Kid.new(4)), g.flip(Leaf.new(1.5)), g.bump(Leaf.new(1)), g.bump(Kid.new(2)), g.bump(Leaf.new(0.5))
p g.leaf_v(true), g.leaf_v(false), g.base_v(true), g.base_v(false)
frozen = Leaf.new(1).freeze
p (g.bump(frozen) rescue "frozen"), frozen.v
a = []
40.times { |i| a << i * i }
p a.size, a[39], a.sum
p(Math.sqrt(16.0), Math.exp(0), Math.sin(0.0), Math.cos(0.0), Math.sinh(0.0), Math.cbrt(27.0), Math.log(1), Math.log2(8), Math.log10(100), Math.tan(0.0), Math.tanh(0.0), Math.atan(0.0), Math.asin(0.0), Math.acos(1.0), Math.cosh(0.0))
g.neg(21)
