# TYPE_FLOW, IVAR_SET: instance_variable_set leaves type flow on. A literal name's variable has no kind in any class (@a of
# Opt and of Other), a computed name in self leaves every variable of the classes self may be of with none (Opt, its
# subclass Sub, and Mixed, which includes the module whose method stores), and the other classes keep theirs (Other's @b).
module Fill
  def fill(h) = h.each { |k, v| instance_variable_set(:"@#{k}", v) }
end
class Opt
  def initialize(h)
    @a = 1
    @b = 2
    h.each { |k, v| instance_variable_set(:"@#{k}", v) }
  end
  def sum = @a + @b
  def twice = @b * 2
end
class Sub < Opt
  def initialize(h)
    super
    @c = 10
  end
  def more = @c + @a
end
class Mixed
  include Fill
  def initialize
    @m = 1
  end
  def m2 = @m + @m
end
class Other
  def initialize
    @a = 3
    @b = 4
  end
  def poke(o) = o.instance_variable_set(:@a, 2.5)
  def sum = @a + @b
end
mixed = Mixed.new
mixed.fill({ m: "m" })
other = Other.new
before = other.sum
other.poke(other)
s = Sub.new({ c: 0.5 })
out = [Opt.new({}).sum, Opt.new({ a: 1.5 }).sum, Opt.new({ b: "x" }).twice, s.more, mixed.m2, before, other.sum]
p out
