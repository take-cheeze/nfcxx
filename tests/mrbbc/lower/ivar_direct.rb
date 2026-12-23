# IVAR_DIRECT: a method's instance variable sites read the slots of self once a guard at its entry has found self's class
# in the family of the method's class. What the guard or a site must leave to the runtime: a subclass whose layout orders
# the names otherwise, a class made at run time, an unset or removed variable, the first set of one, a frozen
# object, and a Float kept unboxed.
class Base
  def initialize(a, b)
    @a = a
    @b = b
  end

  def sum
    @a + @b
  end

  def swap
    t = @a
    @a = @b
    @b = t
    self
  end

  def opt
    @opt
  end

  def opt=(v)
    @opt = v
  end

  def each_twice
    out = []
    2.times { |i| out << @a * (i + 1) + @b }
    out
  end

  def drop_b
    remove_instance_variable(:@b)
  end

  def b
    @b
  end

  def safe_set(v)
    @a = v
    :set
  rescue FrozenError
    :frozen
  end

  def set_a(v)
    @a = v
  end
end

# the same order as Base's, then its own
class Same < Base
  def initialize(a, b, c)
    super(a, b)
    @c = c
  end

  def c
    @c
  end
end

# its own variable first: Base's names are in other slots
class Other < Base
  def initialize(a, b)
    @first = :f
    super
  end

  def first
    @first
  end
end

class Half
  def initialize(v)
    @v = v
    @n = 0
  end

  def step
    @v = @v * 0.5
    @n += 1
    self
  end

  def v
    @v
  end

  def n
    @n
  end
end

out = []
objs = [Base.new(1, 2), Same.new(3, 4, 5), Other.new(6, 7), Base.new(8, 9)]
out << objs.map(&:sum)
out << objs.map { |o| o.swap.sum }
out << objs.map(&:each_twice)
out << [objs[1].c, objs[2].first]
# a class made at run time has no layout of the lowering's
dyn = Class.new(Base).new(10, 20)
out << [dyn.sum, dyn.swap.each_twice]
# unset, then set
out << objs.map(&:opt)
objs[0].opt = :x
objs[2].opt = :y
out << objs.map(&:opt)
# removed, and set again
objs[3].drop_b
out << objs.map(&:b)
objs[3].swap
out << [objs[3].b, objs[3].opt]
# frozen
objs[1].freeze
out << objs.map { |o| o.safe_set(0) }
out << objs.map(&:sum).first(3)
out << (begin; objs[1].set_a(1); rescue FrozenError; :raised; end)
# Floats kept in the variable, and an Integer beside them
hs = [Half.new(3.0), Half.new(8)]
3.times { hs.each(&:step) }
out << hs.map { |h| [h.v, h.n] }
GC.start
out << objs.first(1).map(&:sum)
out.inspect
