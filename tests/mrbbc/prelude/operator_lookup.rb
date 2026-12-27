# an operator of an object keeps the method its class had: a def, a singleton method, an extend, a prepend or a removal changes it
class Vec
  attr_reader :x, :y
  def initialize(x, y); @x = x; @y = y; end
  def +(o) = Vec.new(@x + o.x, @y + o.y)
  def ==(o) = o.is_a?(Vec) && x == o.x
  def <=>(o) = x <=> o.x
  include Comparable
end
def add(a, b) = a + b
def show(v) = [v.class, v.x, v.y]
a = Vec.new(1, 2); b = Vec.new(3, 4)
3.times { p show(add(a, b)) }
p a == b, a != b, a < b, a == 1
class Vec; def +(o) = Vec.new(0, o.y); end
p show(add(a, b))
def b.+(o) = :own
p add(b, a), show(add(a, b))
c = Vec.new(5, 6)
c.extend(Module.new { def +(o) = [:extended, show(super)]; def show(v) = [v.x, v.y] })
p add(c, a), show(add(a, c))
class Sub < Vec; def +(o) = [:sub, super.y]; end
s = Sub.new(7, 8)
p add(s, a), add(s, a), show(add(a, s))
module First; def +(o) = [:first, super.y]; end
Vec.prepend(First)
p add(a, b)
class Bare; end
begin; add(Bare.new, 1); rescue NoMethodError => e; p e.name; end
class Bare; def +(o) = o; end
p add(Bare.new, 1)
class Bare; remove_method :+; end
begin; add(Bare.new, 1); rescue NoMethodError => e; p e.name; end
# a new instance filled in place: the variables' order, a freeze, and an initialize defined again
p a.instance_variables, Vec.new(1, 2.5).y
class Pair; def initialize(l, r); @r = r; @l = l; end; end
def pair = Pair.new(1, 2)
p pair.instance_variables, pair.freeze.frozen?
class Pair; def initialize(l, r); @l = l; @z = r; end; end
p pair.instance_variables, pair.inspect.sub(/0x\h+/, "")
2.times { p :no_parameters }
[[1, 2]].each { p :given_one }
