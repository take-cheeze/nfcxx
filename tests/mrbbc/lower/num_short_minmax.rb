# NUM_SHORT: `[a, b].min`, `.max` and x.clamp(lo, hi) of small Integers are answered in the lowered code; every other pair
# (Floats, mixed kinds, NaN, big Integers, Strings, objects, reversed clamp bounds, nil) takes the runtime's call.
class V
  include Comparable
  attr_reader :n
  def initialize(n) = @n = n
  def <=>(o) = n <=> o.n
  def inspect = "V#{n}"
end
def mm(a, b) = [[a, b].min, [a, b].max]
def cl(x, l, h) = x.clamp(l, h)
def err
  yield
rescue ArgumentError, TypeError, NoMethodError => e
  e.class
end
big = 4611686018427387903
out = []
out << [mm(1, 2), mm(2, 1), mm(3, 3), mm(-5, 4), mm(big, -big - 1), mm(big + 1, big), mm(0, -0)]
out << [mm(1.5, 2), mm(2, 1.5), mm(2.0, 2), mm(2, 2.0), mm("b", "a"), mm(V.new(2), V.new(1))]
out << [err { mm(Float::NAN, 1) }, err { mm(1, Float::NAN) }, err { mm(1, "a") }, err { mm(nil, 1) }]
out << [cl(5, 1, 10), cl(-5, 1, 10), cl(50, 1, 10), cl(1, 1, 1), cl(big, -big, big - 1), cl(big + 1, 0, 9)]
out << [cl(5.5, 1, 10), cl(5, 1.5, 3.5), cl(2, 2.0, 3), cl("c", "a", "b"), cl(V.new(5), V.new(1), V.new(3))]
out << [cl(5, nil, 3), cl(5, 7, nil), err { cl(5, 10, 1) }, err { cl(5, "a", 1) }, err { cl(nil, 1, 2) }, err { cl(Float::NAN, 0, 1) }]
i = 0
t = 0
while i < 50
  t += [i, 25].min + [i, 25].max + i.clamp(10, 40)
  i += 1
end
out << t
out
