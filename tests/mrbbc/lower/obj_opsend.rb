# Operator methods called through the guarded branches (opsend_esc_call, opsend_begin, opsend_call, mrbbc_find_op): `a + b`
# of objects whose class defines + as a method body is dispatched as a send of the name, so the operands stay on the stack
# and the result is made in the caller's slot. Each case lets the open world see one some other way (a store, a return,
# dup, equal?, a singleton or extended operator, a missing operator, a redefined operator, define_method, an Integer, Float,
# String or Array operand) and the values and identities seen later must be the ones it had. Run it with
# MRBBC_GC_THRESHOLD=1 too.
class V
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end

  def +(o) = V.new(@x + o.x, @y + o.y)
  def -(o) = V.new(@x - o.x, @y - o.y)
  def *(k) = V.new(@x * k, @y * k)
  def /(k) = V.new(@x / k, @y / k)
  def dot(o) = @x * o.x + @y * o.y

  def to_s
    "(#{@x},#{@y})"
  end
end

def plain(n)
  s = 0
  d = V.new(1, 2)
  i = 0
  while i < n
    a = V.new(i, 1)
    b = a + d
    c = b * 3
    e = c - a
    f = e / 2
    s += c.dot(a) + b.x + e.y + f.x + (a + b + c).y
    i += 1
  end
  s
end

def accum(n)
  acc = V.new(0.0, 0.0)
  d = V.new(0.5, 0.25)
  i = 0
  while i < n
    acc = acc + d * 0.5
    i += 1
  end
  acc.to_s
end

def chain(n)
  b = V.new(1, 1)
  d = V.new(2, 3)
  i = 0
  while i < n
    b = d + b
    i += 1
  end
  b.x + b.y
end

# numbers, Strings and Arrays in the same methods keep their operators
def mixed(n)
  s = 0
  t = 0.5
  str = "a"
  ary = [1]
  i = 0
  while i < n
    v = V.new(i, i) + V.new(1, 2)
    s = s + v.x * 2 - v.y / 1
    t = t * 2.0 - 0.5
    str = str + "b"
    ary = ary + [i]
    i += 1
  end
  [s, t, str, ary]
end

# a global, an array and a return keep some of them
def stores(n)
  keep = []
  d = V.new(1, 1)
  s = 0
  i = 0
  while i < n
    a = V.new(i, i) + d
    keep << a if i == 1
    $g = a if i == 2
    s += a.x
    i += 1
  end
  [s, keep[0].to_s, $g.to_s]
end

def ret(n) = V.new(n, n) + V.new(1, 1)

# dup, equal? and object_id see the heap copy, and a later write agrees
def ident
  a = V.new(1, 2)
  b = a + a
  c = b.dup
  [b.equal?(b), c.equal?(b), (b - c).to_s, b.object_id == b.object_id]
end

# a singleton operator and an extended one are found by the runtime's path
module Twice
  def +(o) = V.new(x + o.x + o.x, y)
end

def singles
  a = V.new(1, 1)
  def a.+(o) = V.new(100, 100)
  b = V.new(2, 2)
  b.extend(Twice)
  c = V.new(3, 3)
  [(a + c).to_s, (b + c).to_s, (c + c).to_s]
end

# a class without the operator: NoMethodError
class U
  def initialize(x)
    @x = x
  end
end

def missing
  r = []
  begin
    U.new(1) + U.new(2)
  rescue NoMethodError => e
    r << e.class.to_s
  end
  r
end

# an Integer with an object operand, and an operator of another class
class N
  attr_reader :x
  def initialize(x)
    @x = x
  end

  def +(o) = N.new(@x + o.x * 10)
  def coerce(o) = [N.new(o), self]
end

def coerced
  n = N.new(2)
  r = [(n + N.new(3)).x, (N.new(1) + n).x]
  begin
    r << (1 + n).class.to_s
  rescue TypeError => e
    r << e.class.to_s
  end
  r
end

def loop_redef(n)
  s = []
  d = V.new(1, 1)
  i = 0
  while i < n
    a = V.new(i, 0) + d
    s << a.x
    i += 1
  end
  s
end

out = []
out << plain(4) << accum(3) << chain(5) << mixed(3) << stores(4) << ret(2).to_s << ident << singles << missing << coerced
out << loop_redef(2)

# the operator redefined to keep its operands
$kept = []
class V
  def +(o)
    $kept << self << o
    V.new(@x + o.x, @y + o.y)
  end
end
out << plain(2) << loop_redef(2) << $kept.size << $kept.map(&:to_s).first(4)
$kept.clear
r = chain(2)
out << r << $kept.map(&:to_s)

# define_method of the operator
class V
  define_method(:-) { |o| V.new(@x - o.x - 1000, @y) }
end
out << plain(1)
out
