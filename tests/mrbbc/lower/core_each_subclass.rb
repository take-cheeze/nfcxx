# CORE_EACH (err/core_each_redefined.rb is the refusal): each of a subclass of Array or Hash, of a program class that
# includes Enumerable, and of a module are the program's own, called by a send and by Enumerable's methods of the class;
# the builtins of an Array, a Hash or a Range iterate the value itself. (Not here: map, include? and the like of an
# instance of a subclass of Array that has an each of its own, which the pinned mruby runs through that each and the
# runtime does not.)
class Pairs < Array
  def each
    yield :own
    self
  end
end
class Table < Hash
  def each
    yield :key, :value
    self
  end
end
class Bag
  include Enumerable
  def each
    yield 3
    yield 1
    yield 2
  end
end
module Walk
  def each = yield(:walk)
end
class Path
  include Walk
  include Enumerable
end
out = []
Pairs.new([1, 2]).each { |x| out << x }
Table.new.each { |k, v| out << [k, v] }
out << Pairs.new([4, 5]).to_a << Pairs.new([4, 5]).size
out << Bag.new.map { |x| x * 2 } << Bag.new.sort << Bag.new.include?(2) << Bag.new.min << Bag.new.first(2) << Bag.new.inject(:+)
out << Path.new.to_a << Path.new.first
out << [1, 2].map { |x| x + 1 } << { a: 1 }.map { |k, v| [k, v] } << (1..3).select(&:odd?)
out
