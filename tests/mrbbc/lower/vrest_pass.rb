# A rest parameter that is not made (vrest_plan) passed whole to a method that only indexes its parameter
# (vrest_pass_site): the callee is handed the frame's registers, and every other path gets the Array. Covers 0 to 10
# arguments (past the eight registers the rest is an Array), constant, negative, register and Range indexes, a literal
# beside the rest, calls with a receiver, a class method, a parameter passed on again, a rest made before the pass, a loop,
# method_missing, another class's method of the name that keeps its argument, __send__, Strings made at each call, and
# run-time redefinitions to a method that keeps and changes the Array.
def first2(p) = [p[0], p[1]]
def pick(p, i) = p[i]
def tail(p) = p[-1]
def span(p) = p[1..2]
def two(p, q) = p[0].to_s + q[1].to_s
def again(p) = first2(p)
def f(*a) = first2(a)
def g(*a) = [pick(a, 0), pick(a, 2), pick(a, -1), pick(a, 9), tail(a), span(a)]
def h(x, *a) = two(a, [x, x * 2])
def k(*a) = two([7, 8], a)
def deep(*a) = again(a)
def opt(x, y = 5, *a, z) = [x, y, z, pick(a, 0), pick(a, 1)]
def made(*a)
  a << :end
  [pick(a, 0), pick(a, -1), a.size]
end
def sized(*a) = [a.size, a[0], first2(a), a.empty?]
def looped(*a)
  t = []
  i = 0
  while i < 3
    t << pick(a, i)
    i += 1
  end
  t
end
def strs(*a) = pick(a, 0) + pick(a, 1)

class Geo
  def self.mid(p) = (p[0] + p[1]) / 2
  def self.go(*a) = mid(a)
end
class Pt
  def initialize(x) = @x = x
  def norm(q) = q[0] + q[1] + @x
  def via(*a) = norm(a)
  def self_via(*a) = self.norm(a)
  def other(o, *a) = o.norm(a)
end
class Keep
  def norm(q)
    @q = q
    q << 0
    q.size
  end
  attr_reader :q
end
class Ghost
  def method_missing(name, *args) = "#{name}:#{args.inspect}"
  def respond_to_missing?(*) = true
end
def via_ghost(o, *a) = o.norm(a)
def sent(*a) = __send__(:pick, a, 1)

out = []
11.times { |n| out << f(*(1..n).to_a) << g(*(1..n).to_a) }
out << h(1) << h(1, 2, 3) << k << k(4, 5) << deep(3, 4, 5) << deep
out << opt(1, 2) << opt(1, 2, 3) << opt(1, 2, 3, 4, 5, 6)
out << made << made(1, 2) << made(*(1..9).to_a)
out << sized << sized(4, 5)
out << looped(1, 2) << looped(1, 2, 3, 4) << looped(*(1..12).to_a)
out << strs("a", "b") << strs("x" * 3, "y")
out << Geo.go(2, 8) << Geo.go(*(1..9).to_a)
pt = Pt.new(10)
out << pt.via(1, 2) << pt.self_via(3, 4) << pt.other(pt, 5, 6)
kp = Keep.new
out << pt.other(kp, 1, 2) << kp.q << via_ghost(Ghost.new, 1, 2) << via_ghost(pt, 1, 2)
out << sent(1, 2, 3)
# run-time redefinitions: the callee keeps and changes the Array, which the caller then sees
def keeper(*a)
  r = pick(a, 0)
  [r, a.size, a]
end
out << keeper(1, 2)
def pick(p, i)
  p << :more
  $kept = p
  p[i]
end
out << keeper(1, 2) << $kept << f(3, 4) << g(1, 2, 3)
def pick(p, i) = p[i]
out << keeper(5) << g(4, 5, 6)
out
