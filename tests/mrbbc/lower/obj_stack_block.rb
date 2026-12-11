# Stack objects in blocks (stk_blocks): a block body's news are stack sites as a method's are. Each case lets the open world
# see one some other way (a store into a variable of the method, the block's value, an Array, a global, a lambda called
# later, a redefined method, a Fiber) and the values and identities seen later must be the ones it had. Run it with
# MRBBC_GC_THRESHOLD=1 too.
class V
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end

  def +(o) = V.new(@x + o.x, @y + o.y)
  def dot(o) = @x * o.x + @y * o.y

  def to_s
    "(#{@x},#{@y})"
  end
end

def times_sum(n)
  s = 0
  d = V.new(2, 4)
  n.times do |i|
    a = V.new(i, 1)
    b = a + d
    s += b.dot(a) + b.x
  end
  s
end

def kept(n)
  last = nil
  keep = []
  d = V.new(1, 1)
  vals = (0...n).map do |i|
    a = V.new(i, i)
    b = a + d
    last = a if i == 1
    keep << b if i == 2
    $g = a if i == 0
    i.odd? ? b : b.x
  end
  [last.to_s, keep.map(&:to_s), $g.to_s, vals.map(&:to_s)]
end

def each_v(n)
  i = 0
  while i < n
    yield i
    i += 1
  end
end

def yielded(n)
  out = []
  each_v(n) do |i|
    a = V.new(i, 2 * i)
    out << (a + a).dot(a)
  end
  out
end

def lam(n)
  d = V.new(3, 3)
  f = ->(i) { (V.new(i, 0) + d).x }
  g = ->(i) { V.new(i, 1) + d }
  [(0...n).map { |i| f.(i) }, g.(5).to_s]
end

def strings(n)
  r = []
  n.times do |i|
    a = V.new("s#{i}", [i])
    r << a.x + "!" << a.y.size
  end
  r
end

out = []
out << times_sum(5) << kept(4) << yielded(3) << lam(3) << strings(3)

# the operator redefined to keep its receiver and argument
$kept = []
class V
  def +(o)
    $kept << self << o
    V.new(@x + o.x, @y + o.y)
  end
end
out << times_sum(2) << $kept.map(&:to_s) << yielded(2)

f = Fiber.new do
  [1, 2].each do |i|
    a = V.new(i, i)
    Fiber.yield (a + a).to_s
  end
  :done
end
out << f.resume << f.resume << f.resume
out
