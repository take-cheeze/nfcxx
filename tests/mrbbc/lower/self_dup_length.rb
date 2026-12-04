# A self call of a program's length (Object has none) and of the dup, clone, freeze and frozen? builtins on self
class Bag
  attr_accessor :items
  def initialize(items) = @items = items
  def length = @items.size
  def twice = length * 2
  def initialize_copy(other)
    @items = other.items.dup
  end
  def fork
    copy = dup
    copy.items << :more
    copy
  end
  def sealed
    other = clone
    other.freeze
    [frozen?, other.frozen?]
  end
end
b = Bag.new([1, 2])
f = b.fork
[b.twice, f.twice, b.items, f.items, b.sealed]
