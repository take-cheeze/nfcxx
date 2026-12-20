# Hash#each_pair, Array#partition, max_by, min_by, sum, grep and grep_v with a block, in a program that defines the same names on
# its own classes (URI's `pattern.each_pair`): the program's receivers find their methods, the core ones the builtins
class Bag
  def each_pair = yield(:x, 1)
  def partition = yield(7)
  def max_by = yield(8)
  def min_by = yield(9)
  def sum = yield(10)
  def grep(pattern) = yield(pattern)
  def grep_v(pattern) = yield(pattern)
end
out = []
{a: 1}.each_pair { |k, v| out << [k, v] }
Bag.new.each_pair { |k, v| out << [k, v] }
out << [1, 2, 3, 4].partition { |x| x.even? }
out << Bag.new.partition { |x| x + 1 }
out << %w[aa b ccc].max_by { |s| s.size } << %w[aa b ccc].min_by { |s| s.size }
out << Bag.new.max_by { |x| x } << Bag.new.min_by { |x| x }
out << [1, 2].sum { |x| x * 3 } << Bag.new.sum { |x| x }
out << %w[ab cd ae].grep(/a/) { |s| s.upcase } << %w[ab cd].grep_v(/a/) { |s| s * 2 }
out << Bag.new.grep(:g) { |x| x }
out
