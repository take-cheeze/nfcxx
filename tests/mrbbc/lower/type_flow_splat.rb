class Box
  attr_reader :v
  def initialize(v) = @v = v
  def to_a = [@v, @v]
end
class Use
  def three(a, b, c) = [a, b, c]
  def go(xs, b, n)
    k = Box.new(n)
    out = three(*xs)
    out << k.v
    out.concat([1, *xs, 2])
    out.concat([*b, k.v])
    out << [*nil].size << [*xs].size
    ys = [*xs]
    ys << 9
    out << xs.size << ys.size << k.v
    out
  end
  def shared(n)
    t = [n, n + 1, n + 2]
    u = [*t]
    u << 5
    [t.size, u.size, three(*t), [0, *t, *u].size]
  end
end
u = Use.new
[u.go([1, 2, 3], Box.new(7), 4), u.shared(1)]
