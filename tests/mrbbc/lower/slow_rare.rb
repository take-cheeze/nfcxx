# SLOW_RARE (docs/notes/mrbbc-pathb.md): the runtime's call of an operator with an inline way is a rarely run block
# ((unlikely)), where the code generator makes the stores to the frame's registers that only the call reads (FRAME_DEAD).
# The slow ways are taken here, with values in registers on both sides of them: operands that are no small integers
# (Strings, Arrays, Floats, results past the small range, objects with operators of their own), also in the same loop as
# small integers, behind a collection (run with MRBBC_GC_THRESHOLD=1 too), and where the call raises.
class Vec
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end

  def +(o) = Vec.new(@x + o.x, @y + o.y)
  def -(o) = Vec.new(@x - o.x, @y - o.y)
  def *(k) = Vec.new(@x * k, @y * k)
  def <(o) = @x * @x + @y * @y < o.x * o.x + o.y * o.y
  def <=(o) = !(o < self)
  def >(o) = o < self
  def >=(o) = !(self < o)
  def /(k) = Vec.new(@x / k, @y / k)
  def %(k) = Vec.new(@x % k, @y % k)
  def &(o) = Vec.new(@x & o.x, @y & o.y)
  def |(o) = Vec.new(@x | o.x, @y | o.y)
  def ^(o) = Vec.new(@x ^ o.x, @y ^ o.y)
  def >>(k) = Vec.new(@x >> k, @y >> k)
  def to_s = "(#{@x}, #{@y})"
  def inspect = to_s
end

# every operator with an inline way, on whatever the operands are; the locals are read after each slow way
def ops(a, b, k)
  s = a + b
  d = a - b
  p = a * k
  q = a / k
  r = a % k
  lt = a < b
  le = a <= b
  gt = a > b
  ge = a >= b
  [s, d, p, q, r, lt, le, gt, ge, a, b, k].map(&:to_s).join(" ")
end

def bits(a, b, k)
  x = a & b
  y = a | b
  z = a ^ b
  w = a >> k
  [x, y, z, w, a, b, k].map(&:to_s).join(" ")
end

# a comparison that a jump tests (its operands are compared in place, and copied only on the slow way)
def pick(a, b, lo, hi)
  t = lo
  u = hi
  if a < b
    t = "#{lo}<"
  end
  u = "#{hi}>=" if a >= b
  v = a <= b ? lo : hi
  w = a > b ? hi : lo
  [t, u, v, w, a, b].map(&:to_s).join(" ")
end

# == and != are no rare ways (Strings, Symbols and nil are compared as often as Integers): no (unlikely) there
def same(a, b)
  e = a == b
  n = a != b
  t = a == b ? "eq" : "ne"
  "#{e} #{n} #{t} #{a.inspect} #{b.inspect}"
end

# one loop, small integers on most turns and something else on some: the registers hold what both ways read
def mixed(items)
  acc = 0
  seen = []
  i = 0
  while i < items.size
    x = items[i]
    y = x + x
    z = y * 2
    less = x.is_a?(Array) ? "none" : x < y
    seen << "#{i}:#{y}:#{z}:#{less}"
    acc += i if i < 100
    i += 1
  end
  [acc, seen.join(",")]
end

# the slow way allocates (a String, an Array, a boxed Integer) while temporaries of the fast code are live
def churn(n)
  keep = []
  big = 4611686018427387000   # (the small range ends at 4611686018427387903)
  i = 0
  while i < n
    a = "s#{i}"
    b = [i, i + 1]
    c = big + i * 1000   # past the small range on some turns
    d = a + "-" + a
    e = b + b
    f = c - big
    g = c / 3
    keep << "#{d} #{e.size} #{f} #{g} #{a} #{b[1]}"
    i += 1
  end
  keep
end

# the slow way raises: the registers of the method that rescues are what they were
def raising(a, b)
  before = "before #{a.inspect}"
  r = begin
    a + b
  rescue TypeError, NoMethodError, ZeroDivisionError => e
    "#{e.class}"
  end
  r2 = begin
    a < b
  rescue ArgumentError, NoMethodError => e
    "#{e.class}"
  end
  r3 = begin
    a / b
  rescue TypeError, NoMethodError, ZeroDivisionError => e
    "#{e.class}"
  end
  "#{before} #{r} #{r2} #{r3} #{b.inspect}"
end

def guarded
  yield
rescue RangeError, TypeError, NoMethodError, ArgumentError, ZeroDivisionError, FloatDomainError => e
  "#{e.class}"
end

out = []
out << ops(7, 3, 2)
out << ops(7.5, 3, 2)
out << ops(7, 3.25, 2.0)
out << guarded { ops(4611686018427387903, 4611686018427387903, 3) }
out << guarded { ops(-4611686018427387904, 4611686018427387903, 3) }
out << guarded { ops(4611686018427387904, 5, 2) }
out << ops(Vec.new(3, 4), Vec.new(1, 2), 2)
out << bits(12, 10, 1)
out << guarded { bits(4611686018427387904, 1234567890123456789, 3) }
out << bits(Vec.new(12, 5), Vec.new(10, 3), 1)
out << guarded { bits(true, false, 1) }
out << pick(1, 2, "lo", "hi")
out << pick(2, 1, "lo", "hi")
out << pick(1.5, 1, "lo", "hi")
out << pick("a", "b", "lo", "hi")
out << pick(Vec.new(1, 1), Vec.new(0, 1), "lo", "hi")
out << pick(4611686018427387904, 1, "lo", "hi")
out << same(1, 1) << same(1, 2) << same("a", "a") << same(:a, :b) << same(nil, 0) << same(1.0, 1) << same(Vec.new(1, 2), 3)
out << mixed([1, 2, "ab", 3, [4], 5.5, 2305843009213693951, 6, Vec.new(1, 2), 7]).inspect
out << churn(40).join("|")
out << raising(1, 2)
out << raising(1, nil)
out << raising(1, "x")
out << raising(nil, 1)
out << raising(1, 0)
out << raising("a", 1)
out << raising([1], [2])
5.times { |n| out << ops(n, n + 1, n + 1) }
out
