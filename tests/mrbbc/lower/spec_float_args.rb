# Float arguments passed unboxed: an entry of a method whose parameter the call site proves a Float takes its double, and
# the caller passes the double of an unboxed local or an operator's result without boxing it. Reads of the parameter that
# need a value box it once, and that box is the caller's local's too.
def dot(ax, ay, bx, by) = ax * bx + ay * by
def clamp(x, lo, hi)
  if x < lo
    lo
  elsif x > hi
    hi
  else
    x
  end
end
def lerp(a, b, t) = a + (b - a) * t
def same(a) = a
def first(a, b) = a
def both(a, b) = [a, b]
def show(a) = "#{a} #{a * 2.0}"
def keep(a)
  $kept << a
  a * 0.5
end
def twice_eq(a, b) = a.equal?(b)
def nested(a, b) = dot(a, b, a, b) + lerp(a, b, 0.25)
def many(a, b, c, d, e, f, g, h, i, j, k, l, m, n) = a + b + c + d + e + f + g + h + i + j + k + l + m + n
def mixed(a, n) = a * n + n
class Pt
  def initialize(x) = @x = x
  def x = @x
  def setx(v) = @x = v
end
def mk(v) = Pt.new(v)

$kept = []
out = []
s = 0.0
x = 0.0
i = 0
ids = 0
while i < 300
  s += dot(x, 1.5, 0.25, x)
  s += clamp(x, 0.5, 9.0)
  s += lerp(x, 2.0, x * 0.5)
  s += lerp(x * 3.0, x + 1.0, 0.5)
  y = same(x)
  ids += 1 if y.equal?(x)
  z = first(x, x)
  ids += 1 if z.equal?(x) && z.equal?(y)
  ids += 1 if twice_eq(x, x)
  s += nested(x, x + 0.5)
  s += mixed(x, i)
  s += many(x, x, x, x, x, x, x, x, x, x, x, x, x, 1.0)
  x += 0.125
  i += 1
end
out << s << ids
# a parameter read as a value: a String, an Array, a global and an object's instance variable
t = 0.5
r = []
j = 0
while j < 5
  r << show(t * 3.0) << both(t, t + 1.0)
  r << keep(t + 0.25)
  r << mk(t * 2.0).x
  t += 1.0
  j += 1
end
out << r << $kept
# NaN, the infinities and -0.0 pass through as they are
nan = 0.0 / 0.0
inf = 1.0 / 0.0
w = []
k = 0
while k < 3
  w << same(nan).nan? << same(-inf) << same(-0.0).to_s << lerp(inf, 1.0, 0.5) << dot(-0.0, 1.0, 0.0, 1.0).to_s
  w << clamp(nan, 0.0, 1.0).nan? << same(nan * 1.0).nan?
  k += 1
end
out << w
# a redefinition while the loop runs: the new method gets boxed values
v = 0.0
acc = []
m = 0
while m < 6
  acc << lerp(v, 1.0, 0.5)
  if m == 2
    Object.define_method(:lerp) { |a, b, tt| [a, b, tt] }
  end
  if m == 4
    def lerp(a, b, t) = a - b - t
  end
  v += 0.5
  m += 1
end
out << acc
# the collector runs while doubles are staged
g = []
q = 0.25
n = 0
while n < 200
  g << same(q * 2.0) if n % 50 == 0
  q = lerp(q, 2.0, 0.5) + clamp(q * 1.0, 0.0, 3.0) - dot(q, q, 1.0, 0.0) * 0.0 + n.to_s.size * 0.0
  n += 1
end
out << g << q
out
