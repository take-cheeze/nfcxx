# CORE_FIRST does not hold where a definition of the name is on a core value's chain: a subclass of Array, a reopened
# String, a module included in Hash, a top-level def (Object's). The lookup finds each of them.
class Stack < Array
  def size = 100 + count
  def first = :stack_first
end
class String
  def last = self[-1]
  def call(x) = "#{self}(#{x})"
end
module Counted
  def length = :counted
end
class Hash
  include Counted
end
def empty? = :top_level
class Box
  def size = 1
  def length = 2
  def first = 3
  def last = 4
  def call(x) = x
  def empty? = false
end
st = Stack.new
st << 1 << 2
[st.size, [1, 2].size, st.first, [1, 2].first, "abc".last, [1, 2].last, "f".call(1), ->(x) { x }.call(2),
 { a: 1 }.length, [1].length, "ab".length, empty?, Box.new.size, Box.new.empty?,
 [st, [3], "s", { a: 1 }, Box.new].map { |v| [v.size, v.length] }]
