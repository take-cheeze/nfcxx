# The first set of a variable through a site's cache (an initialize run for the second object of its class and after): the
# slot is taken by the layout with no lookup of the name. The order of instance_variables, a subclass with more variables,
# variables set in another order or not at all, and a frozen object are as with the lookup.
class Unit
  def initialize(a, b, late)
    @hp = a
    @sp = b
    @late = 1 if late
  end
  def later = (@late = 2; @extra = 3; self)
  def reverse = (@sp = 9; @hp = 8; self)
  def vars = instance_variables
  def read = [@hp, @sp, @late, @extra]
end

class Boss < Unit
  def initialize(a)
    super(a, a + 1, false)
    @rage = a * 2
  end
end

us = [Unit.new(1, 2, false), Unit.new(3, 4, true), Unit.new(5, 6, false), Boss.new(7), Boss.new(8)]
us.each { |u| p u.vars, u.read }
us.each { |u| p u.later.vars, u.read }
3.times do
  o = Unit.allocate
  p o.vars, o.reverse.vars, o.read, o.later.vars
end
f = Unit.new(1, 2, false).freeze
p (f.later rescue "frozen"), f.vars, f.read
g = Unit.allocate.freeze
p (g.reverse rescue "frozen"), g.vars
us.size
