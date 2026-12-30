# A send of one of Enumerable's names to an object asks whether the program has the module (enum_mixin_value), and the miss is
# kept until a class or a constant is made: the answers before a class includes it, after, and for a class made later.
class Plain
  def first; :own_first; end
  def map; :own_map; end
end
class Bag
  def initialize(*a); @a = a; end
  def each; @a.each { |x| yield x }; end
end
pl = Plain.new
b = Bag.new(3, 1, 2)
r = [pl.first, pl.map]
r << (begin; b.sort; rescue NoMethodError; :none; end)
r << (begin; b.min; rescue NoMethodError; :none; end)
class Bag; include Enumerable; end
r << b.sort << b.map { |x| x * 2 } << pl.first
Late = Class.new { include Enumerable; def each; yield 7; yield 5; end }
r << Late.new.min << pl.map
r
