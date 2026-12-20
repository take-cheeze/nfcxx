# to_enum(:m) { size } and enum_for: the block gives Enumerator#size (Array#extract! of active_support's core_ext)
class Bag
  def initialize(*a) = @a = a
  def size = @a.size
  def each_odd
    return to_enum(:each_odd) { size } unless block_given?
    @a.each { |x| yield x if x.odd? }
  end
  def each_arg(n)
    return enum_for(:each_arg, n) { n * 2 } unless block_given?
    n.times { |i| yield i }
  end
  def plain
    return to_enum(:plain) unless block_given?
    yield 1
  end
end
b = Bag.new(1, 2, 3, 4, 5)
[b.each_odd.size, b.each_arg(4).size, b.plain.size, b.each_odd.to_a]
