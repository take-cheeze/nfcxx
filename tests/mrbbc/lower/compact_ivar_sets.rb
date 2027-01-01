# --compact: an instance variable's set is mrbbc_setiv_ic. Its first two cases make no call: the site's own object, and an
# object of the site's class whose slot is set or is the next an initialize fills. The others go the long way: a frozen
# object, variables set in another order, a subclass at the same site, an object that got a variable by name first, and a
# class whose layout grows after the site has seen it.
class Pt
  def initialize(x, y, swap = false)
    if swap
      @y = y
      @x = x
    else
      @x = x
      @y = y
    end
  end
  def move(d)
    @x = @x + d
    @y = @y + d
    self
  end
  def late(v)
    @late = v
    self
  end
  def to_a = [@x, @y, @late]
end
class Pt3 < Pt
  def initialize(x, y, z)
    super(x, y)
    @z = z
  end
  def to_a = super + [@z]
end
out = []
4.times do |i|
  out << Pt.new(i, i + 1).to_a
  out << Pt.new(i, i + 1, true).move(2).to_a
  out << Pt3.new(i, 1, 2).move(1).late(9).to_a
end
a = Pt.new(1, 2)
3.times { |i| a.move(i) }
out << a.to_a
f = Pt.new(1, 2).freeze
out << (begin; f.move(1); rescue => e; e.class.name; end)
out << f.to_a
g = Pt.new(3, 4)
g.instance_variable_set(:@late, 7)
out << g.move(1).to_a
h = Pt.new(5, 6)
h.late(1).late(2)
out << h.to_a
out << Pt.new(7, 8).late(3).move(1).to_a
out
