# A splat of a Struct spreads its members (Struct#to_a); a program to_a wins, and a Data or a plain object is one value.
S = Struct.new(:a, :b)
class T < S; end
class O; end
W = Struct.new(:a, :b) do
  def to_a = [:mine]
end
D = Data.define(:x, :y)
U = Struct.new(:a)
def f(x, y = 9, *r) = [x, y, r]
s = S.new(1, 2)
t = T.new(3, 4)
w = W.new(1, 2)
u = U.new([1, 2])
a, b = *s
x, *rest = *s
c, d = *O.new
p1, p2 = *u
r = [[a, b], [*s], [x, rest], f(*s), f(0, *t), s.to_a, t.to_a, [*t, *s], s.deconstruct, [c.class, d], [*O.new].size]
r + [[*w], w.to_a, [*D.new(x: 1, y: 2)].size, u.to_a, [*u], p1, p2, U.new.to_a, [*U.new]]
