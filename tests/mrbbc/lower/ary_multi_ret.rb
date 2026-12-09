# Methods whose every return is a new literal array of the same n values (multi_ret), destructured right after a self
# call: the values come back in the caller's registers, with no array. Other calls of them still get the array; a call that
# finds another method (one defined later, of another length or giving one value) destructures what it gives.
def pair(a, b) = [a + b, a - b]
def pick(f, a, b)
  if f
    return [a, b]
  end
  [b, a]
end
def three(a) = [a, a * 2, a * 3]
def uneven(a) = a > 0 ? [a, 1] : [a, 2, 3]
def checked(a)
  raise ArgumentError, "negative" if a < 0
  [a, -a]
end
def r1
  s, d = pair(5, 3)
  x, y = pick(true, :a, :b)
  u, v = pick(false, "a", "b")
  p1, p2, p3 = three(2)
  q1, q2 = three(4)
  w1, w2 = uneven(1)
  z1, z2 = uneven(-1)
  whole = pair(1, 1)
  e = begin
    c1, c2 = checked(-1)
    [c1, c2]
  rescue ArgumentError => err
    err.message
  end
  f1, f2 = checked(7)
  [s, d, x, y, u, v, p1, p2, p3, q1, q2, w1, w2, z1, z2, whole, e, f1, f2]
end
class Pt
  def initialize(x) = @x = x
  def pair(a, b) = [@x + a, @x + b]
  def go
    a, b = pair(1, 2)
    m, n = pair(a, b)
    [a, b, m, n]
  end
end
out = [r1, Pt.new(10).go]
t = 0
i = 0
while i < 100
  s, d = pair(i, 3)
  g, h = Pt.new(i).pair(s, d)
  t += s * d + g - h
  i += 1
end
out << t
# redefined at run time: the same calls now find a method that gives one value, then one of three values
class Object
  def pair(a, b) = a * b
end
out << r1
def pair(a, b) = [a, b, a + b]
out << r1
out << Pt.new(1).go
out
