# IVAR_CLASS: an instance variable site that sees one object after another of a class reads the slot the last one had.
# The cases the hit must leave to the runtime: an unset slot, an object with fewer slots than the class has now, an
# unboxed Float, and another class at the same site.
class Pt
  def initialize(x, y)
    @x = x
    @y = y
  end

  def x
    @x
  end

  def sum
    @x + @y
  end

  def late
    @late
  end

  def late=(v)
    @late = v
  end

  def clear_y
    remove_instance_variable(:@y)
  end

  def y
    @y
  end
end

class Pt3 < Pt
  def initialize(x, y, z)
    super(x, y)
    @z = z
  end

  def z
    @z
  end
end

module Named
  def name_of
    @name
  end
end

class A
  include Named
  def initialize(n)
    @name = n
  end
end

class B
  include Named
  def initialize(n)
    @pad = 0
    @name = n
  end
end

class F
  def initialize(v)
    @v = v
  end

  def half
    @v = @v * 0.5
  end

  def v
    @v
  end
end

pts = (1..6).map { |i| Pt.new(i, i * 10) }
out = []
out << pts.map(&:sum)
out << pts.map(&:x)
# a subclass's objects at the same sites
mixed = [Pt.new(1, 2), Pt3.new(3, 4, 5), Pt.new(6, 7), Pt3.new(8, 9, 10)]
out << mixed.map(&:sum)
out << mixed.select { |p| p.is_a?(Pt3) }.map(&:z)
# unset in some, set in others; and a variable the class learns after its first objects exist
out << pts.map(&:late)
pts[1].late = :b
pts[4].late = :e
out << pts.map(&:late)
newer = Pt.new(7, 70)
newer.late = :n
out << (pts + [newer]).map(&:late)
# removed in one object
pts[2].clear_y
out << pts.map(&:y)
# set through the cell on a frozen object
pts[5].freeze
out << pts.map { |p| (p.late = :z) rescue :frozen }
# two classes with the name in different slots, through a module's method
named = [A.new("a"), B.new("b"), A.new("c"), B.new("d"), B.new("e")]
out << named.map(&:name_of)
# Floats kept in the variable
fs = [F.new(3.0), F.new(5.0), F.new(8)]
fs.each(&:half)
out << fs.map(&:v)
# after a collection, and with objects made since
GC.start
more = (1..4).map { |i| Pt.new(i * 2, i) }
out << (pts.first(2) + more).map(&:sum)
out.inspect
