# CORE_REDEF_LOWER: a method that the program defines in Enumerable is what a Hash and a Range run (an Array keeps its own
# map and collect, and runs the program's each_with_index), and one a module prepends or includes into a core class, and one
# of a class_eval block or a define_method.
module Enumerable
  def map
    r = []
    each { |x| r << "m#{x}" }
    r
  end

  def each_with_index
    yield :ewi, 0
  end
end
module Mine
  def first = "mine"
end
class Array
  prepend Mine
end
Integer.class_eval do
  def abs = "abs"
end
class Integer
  %w[- *].each { |op| define_method(op) { |_o| "dm" + op } }
end
def g(x) = x.map { |v| v }
r = []
[1].each_with_index { |x, i| r << x }
(1..2).each_with_index { |x, i| r << x }
a = 5
res = [[1, 2].map { |x| x }, g(1..2), (1..2).map { |x| x }, { 1 => 2 }.map { |k| k }, r, [3].first, -3.abs, a - 1, a * 2]
res
