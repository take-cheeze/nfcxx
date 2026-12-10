# a long-lived tree beside many short-lived ones (the classic binary-trees shape)
class Node
  def initialize(l, r)
    @l = l
    @r = r
  end
  def check
    @l ? 1 + @l.check + @r.check : 1
  end
end
def make(d)
  d == 0 ? Node.new(nil, nil) : Node.new(make(d - 1), make(d - 1))
end
long_lived = make(16)
total = 0
d = 4
while d <= 16
  iters = 1 << (16 - d + 4)
  i = 0
  while i < iters
    total += make(d).check
    i += 1
  end
  d += 4
end
total + long_lived.check
