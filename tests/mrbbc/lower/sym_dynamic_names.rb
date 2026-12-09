# Symbols of names built at run time, between static ones (the runtime caches a symbol by the address of its name only for
# the address it keeps)
class Bag
  attr_reader :a, :b
  def initialize
    @a = 1
    @b = 2
  end
  def m0 = :zero
  def m1 = :one
  def m2 = :two
end
r = []
bags = (0...3).map { Bag.new }
r << bags.map { |x| x.a + x.b }
r << (0...4).map { |i| "s#{i % 2}".to_sym } << ("s" + "0").to_sym.equal?(:s0) << ("a" + "b").to_sym
r << (0..3).map { |i| bags[0].respond_to?("m#{i}") }
h = {}
(0...4).each { |i| h["k#{i % 2}".to_sym] = i }
r << h << h[:k1]
r
