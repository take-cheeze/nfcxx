# A program that defines sum, first, last and empty? on Array, and size and length on a class of its own: a literal
# array's call of one of those names may be the program's, so the array is made (the fused builtins of
# ary_literal_noescape2.rb are off); min, which it does not define, is still fused. GETIDX of an Array and an Integer is the
# VM's own (as mruby's).
class Array
  def sum = "own sum"
  def first = :own_first
  def empty? = :own_empty
  def last = :own_last
end
class Box
  def size = 99
  def length = 98
end
def f(a, b) = [[a, b].sum, [a, b].first, [a, b].size, [a, b].empty?, [a, b].last, [a, b].length, [a, b].min]
def g(a, i) = [a, 2][i]
[f(1, 2), g(1, 0), g(1, 1), [g(3, -1)].first, Box.new.size + Box.new.length]
