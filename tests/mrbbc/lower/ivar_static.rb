# A program class's layout is fixed before it has instances, from the names its methods set (IVAR_LAYOUT): instances
# that set them in another order, set a name the layout lacks, remove one, or are copied or frozen keep their values, as
# do subclasses that set their own names before or after super, a module's names and attribute writers.
module Tagged
  def tag(t) = (@tag = t; self)
end

class Base
  include Tagged
  attr_writer :w
  attr_reader :w

  def initialize(a)
    @a = a
    setup
  end

  def setup = (@b = @a * 2)
  def later = (@c = :c; self)
  def vals = [@a, @b, @c, @w, @tag]
end

class Early < Base
  def initialize(a)
    @e = :early
    super
    self.w = :w
  end

  def vals = super + [@e, @f]
  def more = (@f = 1; self)
end

class Late < Base
  def initialize(a)
    super
    @l = :late
  end

  def vals = super + [@l]
end

class Base
  def reopened = (@r = :r; self)
end

objs = [Base.new(1), Base.new(2).later, Base.new(3).tag(:t).later, Early.new(4), Early.new(5).more.tag(:x),
        Late.new(6).later, Base.new(7).reopened]
odd = Base.new(8)
odd.instance_variable_set(:@zz, 9)
odd.later
objs << odd
gone = Late.new(10).later
gone.remove_instance_variable(:@b)
gone.instance_variable_set(:@b, :again)
objs << gone
objs << gone.dup.tag(:dup) << objs[1].clone
frozen = Early.new(11).freeze
err = begin
  frozen.more
  :none
rescue FrozenError
  :frozen
end
junk = (0...2000).map { |n| "j#{n}" * 2 }
[objs.map { |o| o.vals }, objs.map { |o| %i[@a @b @c @zz @tag].map { |n| o.instance_variable_defined?(n) } }, frozen.vals, err, junk.size]
