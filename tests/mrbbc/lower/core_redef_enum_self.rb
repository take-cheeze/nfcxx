# CORE_REDEF_LOWER: a method of Enumerable's that the program defines runs on collections too, so a self call in it is not
# bound to a method of a class that includes Enumerable; the collections get the module also when it was read before.
module Enumerable
  def inject(a)
    r = [:mine, a, tag, respond_to?(:zz), self.class, is_a?(Array), frozen?, size_of]
    each { |x| r << x << tag }
    r
  end
  def tag = "base"
  def size_of = count
  def sum
    t = 0
    each { |x| t += x }
    [t, @xs, extra]
  end
  def extra = nil
end
class Bag
  include Enumerable
  def initialize(x) = @xs = x
  def each(&blk) = @xs.each(&blk)
  def tag = "bag"
  def size = 100
end
def f(c) = c.inject(0) { |s, x| s + x }
def g(c) = c.sum
res = [f([1]), f(Bag.new([2])), f(3..4), f({a: 1}), g([2]), g(Bag.new([5])), g(3..4)]
res
