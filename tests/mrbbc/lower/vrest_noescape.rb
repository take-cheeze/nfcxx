# Rest parameters that do not escape (vrest_plan in mrb_lower.cpp): a `*a` that the body only indexes, asks the size of or
# passes on in a splat call is not made as an Array. Each method below is checked against mruby, with every argument count
# around the frame's eight registers, and the uses that make the Array after all.
def first_plus_size(*a) = a[0] + a.size
def at(i, *a) = a[i]
def ends(*a) = [a.first, a.last, a.empty?, a.length]
def neg(*a) = [a[-1], a[-2], a[5], a[-9]]
def by_range(*a) = a[1..2]
def after_opt(x, y = 10, *a) = [x, y, a.size, a[0]]
def post_rest(x, *a, y) = [x, a.size, a[0], y]

def t(x, y) = x + y
def t_any(*r) = r
def wrap(*a, &b) = t(*a, &b)
def fwd(...) = t_any(...)
def fwd_kw(*a, **k) = t_kw(*a, **k)
def t_kw(*r, k: 0) = [r, k]
def fwd_blk(*a, &b) = yielder(*a, &b)
def yielder(*r) = yield(r)
def via_send(*a) = __send__(:t_any, *a)
def into_push(*a) = [0].push(*a)
def into_new(*a) = Pt.new(*a)
def kw_rest(*a, k: 1) = a.size + k

class Pt
  attr_reader :x, :y
  def initialize(x, y = 7)
    @x = x
    @y = y
  end
end

# the Array is made: mutated, captured by a block, returned, passed whole
def mutate(*a)
  a << 9
  a.shift
  [a[0], a.size, a]
end
def captured(*a) = [1, 2].map { |i| a.size + i }
def returned(*a) = a
def passed(*a) = t_any(a)
def reassigned(*a)
  a = [a.size]
  a[0]
end
def mixed(*a)
  n = a.size
  a.each { |v| n += v }
  [n, a[0]]
end
def forced_then_index(*a)
  b = a.dup
  [a[0], b.size, a.size]
end

# super with the splat and zsuper read the rest as an Array
class Base
  def m(*r) = r.sum
end
class Sub < Base
  def m(*a) = [a.size, a[0], super(*a)]
end
class Sub2 < Base
  def m(*a) = [a.size, super]
end
# a Range index and a GC in between: the Array is made from the registers
def slice_after(*a)
  x = a.size
  junk = (1..50).map { |i| "s#{i}" }
  [a[0..1], x, junk.size]
end

out = []
(1..10).each do |n|
  args = (1..n).to_a
  out << first_plus_size(*args) << at(n - 1, *args) << ends(*args) << neg(*args) << by_range(*args)
  out << (n >= 2 ? wrap(*args.take(2)) : :none) << fwd(*args) << fwd(*args, k: n) << fwd_kw(*args) << fwd_kw(*args, k: n)
  out << fwd_blk(*args) { |r| r.size } << via_send(*args) << into_push(*args) << kw_rest(*args) << kw_rest(*args, k: 3)
  out << after_opt(*args) << (n >= 2 ? post_rest(*args) : :none) << into_new(*args.take(2)).x
  out << mutate(*args) << captured(*args) << returned(*args) << passed(*args) << reassigned(*args) << mixed(*args)
  out << forced_then_index(*args)
  out << Sub.new.m(*args) << Sub2.new.m(*args) << slice_after(*args)
end
out << ends << neg << by_range << after_opt(1) << fwd << fwd(k: 1) << fwd_kw << into_push << kw_rest << into_new(5).y
out << wrap(1, 2) { } << mutate << captured << returned
# a redefinition of the target reaches the forwarding call
def t(x, y) = x * y
out << wrap(3, 4)
def t_any(*r) = r.reverse
out << fwd(1, 2, 3) << fwd_kw(1, 2)
out
