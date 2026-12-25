# FAST_ENTRY: a program that defines the operators the fast code would do itself (the methods have none then), and a reader
# of a class whose instances keep their variables in another order.
class Integer
  def &(other) = "and #{other}"
  def |(other) = "or #{other}"
end

class Flag
  def &(other) = :flag_and
  def !=(other) = :flag_ne
  def <(other) = true
  def +(other) = :flag_add
end

class Unit
  attr_accessor :mask
  def initialize(mask) = @mask = mask
  def dead = (@mask & 1) != 0
  def flags = @mask | 6
  def low(x) = @mask < x
  def add(x) = @mask + x
  def ne(x) = @mask != x
end

class Late < Unit
  def initialize(mask)
    @first = 1
    @second = 2
    super
  end
end

class Plain
  def initialize(v) = @v = v
  def low(x) = @v < x
  def add(x) = @v + x
  def eq(x) = @v == x
end

q = Plain.new(Flag.new)
p q.low(1), q.add(1), q.eq(1), Plain.new(3).low(4), Plain.new(3).add(4), Plain.new(3).eq(3), (Plain.new(3).low(Flag.new) rescue "raised")
u = Unit.new(5)
p u.dead, u.flags, u.low(9), u.add(1), u.ne(5)
f = Unit.new(Flag.new)
p f.dead, f.low(1), f.add(1), f.ne(1)
l = Late.new(8)
p l.dead, l.flags, l.low(9), l.add(1), l.ne(8)
l.add(2)
