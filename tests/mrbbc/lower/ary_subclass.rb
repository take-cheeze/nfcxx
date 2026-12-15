# A program's subclass of Array: its instances are Arrays of the class, with the subclass's methods and initialize
class Bag < Array
  def twice
    size * 2
  end
end
class Pair < Array
  def initialize(a, b)
    push(a, b)
  end
end
b = Bag.new
b.push(1, 2) << 3
c = b.dup
pr = Pair.new(4, 5)
r = [b, b.class, b.is_a?(Array), b.is_a?(Bag), [1].is_a?(Bag), b.twice, c.class, c, b.map { |x| x * 2 }.class]
r << pr << pr.class << (Bag === b) << (b == [1, 2, 3]) << b.first << b.inspect
r
