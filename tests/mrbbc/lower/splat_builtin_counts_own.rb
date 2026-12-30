# SPLAT_COUNTS, the assumption broken: the program has a method of the builtin's name, so a splat's call looks the receiver's
# method up first (its own first, of any count), and an Array's is the builtin by the name and the count at run time.
class Queue2
  def initialize(*items) = @items = items
  def first(n = 1, from = 0) = @items[from, n]
  def last(*n) = n.empty? ? @items[-1] : [:last, *n]
end
class Array
  def take(*n) = [:own_take, *n]
end
q = Queue2.new(5, 6, 7, 8)
a = [1, 2, 3, 4]
out = []
[[], [2], [2, 1]].each { |c| out << q.first(*c) }
[[], [1], [1, 2, 3]].each { |c| out << q.last(*c) }
[[], [2]].each { |c| out << a.first(*c) << a.last(*c) }
out << a.take(*[2]) << a.take(*[])
out
