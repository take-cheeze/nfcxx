# The assumption of ary_include_far.rb broken: Array#include? is the program's and keeps its receiver, so the array is made.
KEPT = []
class Array
  def include?(x)
    KEPT << self
    any? { |y| y == x } ? :yes : :no
  end
end
class Box
  def initialize(v) = @v = v
  def iv(a) = [a, 2].include?(@v)
end
def words(x) = %w[a bb].include?("b" + x)
def blk(a, x) = [a, 2].include?(x.find { |y| y > 1 })
r = [Box.new(2).iv(1), Box.new(3).iv(1), words("b"), words("c"), blk(3, [1, 3]), blk(1, [1])]
r << KEPT.size << KEPT
r
