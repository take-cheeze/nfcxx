# Sealed bodies that pass their parameters on (stk_deep_sealed, stk_deep_bad, stk_deep_callees): a stack object passed to
# a body that passes it on to another body, two and three levels down, with self and the arguments in any position. Each
# case lets the open world see one at the deepest level some other way (a method redefined there to keep its parameter, a
# global, method_missing, a new instance variable, recursion, the same object at two positions) and the values and
# identities seen later at every level must be the ones it had. Run it with MRBBC_GC_THRESHOLD=1 too.
class P
  attr_reader :x, :y
  attr_writer :x
  def initialize(x, y)
    @x = x
    @y = y
  end

  def dx(o) = @x - o.x
  def dy(o) = @y - o.y
  def dist2(o) = dx(o) * dx(o) + dy(o) * dy(o)
  def near?(o, r) = dist2(o) < r * r
  def far?(o, r) = !o.near?(self, r)
  def bump(o)
    @x += 1
    o.x = o.x + dx(o)
  end

  def walk(o, n)
    return dist2(o) if n == 0
    o.walk(self, n - 1)
  end

  def to_s
    "(#{@x},#{@y})"
  end
end

def plain(n)
  out = []
  i = 0
  while i < n
    a = P.new(i, 3)
    b = P.new(7, i)
    out << a.near?(b, 5) << a.far?(b, 3) << a.near?(a, 1) << a.walk(b, i)
    a.bump(b)
    out << a.x << b.x << a.dist2(b)
    i += 1
  end
  out
end

# strings that only the objects hold survive collections
class S
  attr_reader :s
  def initialize(s, k)
    @s = s
    @k = k
  end

  def len(o) = @s.size + o.s.size
  def both(o) = len(o) + o.len(self)
end

def strings(n)
  t = 0
  i = 0
  while i < n
    a = S.new("a" * (i + 1), [i])
    b = S.new("b#{i}" * 2, nil)
    pad = "pad" * i
    t += a.both(b) + pad.size
    i += 1
  end
  t
end

out = []
out << plain(4) << strings(5)

# the deepest body redefined to keep its parameter: the object moves there, and every level above holds the copy
$kept = []
class P
  def dy(o)
    $kept << o
    @y - o.y
  end
end

def ident(n)
  out = []
  i = 0
  while i < n
    a = P.new(i, 1)
    b = P.new(2, 2)
    out << a.near?(b, 3) << $kept.last.equal?(b)
    b.x = 40 + i
    out << $kept.last.x << b.dist2(a) << $kept.last.equal?(a)
    i += 1
  end
  out
end
out << ident(3) << $kept.size << $kept.map(&:to_s)

# method_missing two levels down
class P
  def dy(o) = o.nope
  def method_missing(name, *args)
    $kept << self
    0
  end
end
$kept = []
out << plain(2) << $kept.map(&:to_s)

# an instance variable added two levels down
class P
  def dy(o)
    o.tag
    0
  end

  def tag
    @t = 9
  end

  def t = @t
end

def tags(n)
  out = []
  i = 0
  while i < n
    a = P.new(i, 1)
    b = P.new(1, 1)
    a.near?(b, 2)
    out << b.t << b.to_s
    i += 1
  end
  out
end
out << tags(2)

f = Fiber.new do
  Fiber.yield plain(1)
  strings(2)
end
out << f.resume << f.resume
out
