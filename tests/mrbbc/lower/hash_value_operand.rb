# Which side a builtin asks `==` of, with a program's ==: Hash#value? and has_value? ask the argument (`arg == value`, the
# pinned mruby's mrb_equal(arg, value)); Hash#key, Array#include?, index, rindex, count, delete, find_index, member? and
# Array#rassoc ask the element (`element == arg`).
$log = []
class K
  attr_reader :n
  def initialize(n) = @n = n
  def ==(o)
    $log << [:eq, @n, o.is_a?(K) ? o.n : o]
    o.is_a?(K) ? @n == o.n : @n == o
  end
  def inspect = "K#{@n}"
end
def t
  $log = []
  r = yield
  [r, $log]
end
k1 = K.new(1); k2 = K.new(2); k3 = K.new(2)
h = { a: k1, b: k2 }
a = [k1, k2]
out = []
out << t { h.value?(k3) } << t { h.has_value?(k3) } << t { h.value?(K.new(9)) } << t { { a: 1, b: 2 }.value?(k3) } << t { { a: "s", b: nil }.has_value?(k3) }
out << t { h.key(k3) } << t { h.key(K.new(9)) }
out << t { a.include?(k3) } << t { a.index(k3) } << t { a.rindex(k3) } << t { a.count(k3) } << t { a.find_index(k3) } << t { a.member?(k3) }
out << t { [[1, k1], [2, k2]].rassoc(k3) } << t { a.dup.delete(k3) } << t { a.include?(2) } << t { [1, 2].include?(k3) }
out
