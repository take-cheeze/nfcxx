# OWN_SUM of arrays: a sum whose left operand is a literal array, which nothing else holds (or another such sum), appends to
# it. No Array that the program can see may change, and other operands raise as they do elsewhere.
class List < Array
end
class Num
  def initialize(n) = @n = n
  def +(o) = [@n, o]
end
def head(a, x) = [a] + x
def both(a, x, b) = [a] + x + [b]
def cmd(o, f) = ["-c"] + o + ["-o", f] + o
def none(x) = [] + x + x
def left(x) = x + [1] + x
def pick(x, c) = [0] + (c ? x : [:none])
def blk(x) = [0] + x.map { |y| y * 2 } + x.select { |y| y > 1 }
def nest(x) = x.is_a?(Array) ? [:l] + x.flat_map { |y| nest(y) } + [:r] : [x]
def keep(x)
  s = [0] + x
  t = s + [1]
  u = s + x
  s << 9
  [s, t, u]
end
def seen(x)
  [(l = [1]) + x, l]
end
def flt(x, f) = [f, 1.5] + x + [f + 0.5]
def twice(x) = 2.times.map { |i| [i] + x + [i] }
def self_arg(x) = [x.size] + x + x + (x << :z)
def grow(n)
  s = []
  n.times { |i| s = [i] + s + [i] }
  s
end
def err
  yield
rescue TypeError, NoMethodError => e
  e.class
end
q = [1, 2]
o = ["-O2"]
r = [head(0, q), both(0, q, 3), cmd(o, "x.o"), none(q), none([]), left(q), pick(q, true), pick(q, false), blk(q), q, o]
r << nest([1, [2, [], 3]]) << keep(q) << seen(q) << flt([2.5], 0.25) << twice(q) << self_arg([1, 2]) << grow(12)
l = List.new
l << 5 << 6
r << head(0, l) << head(0, l).class << l.size << head(0, [1, 2].freeze) << head(0, [1, 2].freeze).frozen?
r << err { head(0, 1) } << err { head(0, nil) } << err { head(0, "s") } << err { both(0, [1], 2).size } << Num.new(3) + [4]
r << err { "s" + [1] } << err { [1] + "s" }
f = [0.5, 1.5]
f[0] += 1.0
r << head(2.5, f) << f << head(0, (1..40).to_a).size << head(q, q) << q
r
