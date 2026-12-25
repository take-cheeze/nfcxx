# The runtime's first path of each and map (of an Array): the receiver grows, shrinks or is replaced in the loop, the loop is
# left early, and the same site then gets a Hash, a Range or an object of the program's.
def go(x)
  out = []
  x.each { |v| out << v }
  out
end
def mp(x) = x.map { |v| [v] }
class Own
  include Enumerable
  def each
    yield 1
    yield 2
    self
  end
end
class Plain
  def each = yield(:plain)
  def map = [yield(:m)]
end
[[1, 2], { a: 1 }, 1..3, [], Own.new, Plain.new, [nil]].each { |x| p go(x), mp(x) }
a = [1, 2, 3]
r = a.each { |v| a << v + 10 if a.size < 6 }
p a, r.equal?(a)
b = [1, 2, 3, 4]
p b.map { |v| b.pop if v < 3; v }, b
def early(x)
  x.each { |v| return v if v > 1 }
  :none
end
p early([1, 2, 3]), early([0]), early([5])
def raises(x)
  x.map { |v| v == 2 ? raise("two") : v }
rescue RuntimeError => e
  e.message
end
p raises([1, 2]), raises([3]), raises({ 1 => 2 }), raises(4..5)
p [[1, 2], [3, 4]].each { |x, y| p x + y }, [[1, 2]].map { |x, y| y }
