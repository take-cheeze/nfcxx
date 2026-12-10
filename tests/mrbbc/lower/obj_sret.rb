# Objects a callee makes in its caller's slot (sret_news, sret_ask, mrbbc_sret_ask, mrbbc_sret_take): a method whose last
# act is a new returns an instance made in a slot of the caller's C frame when the caller asked. Each case lets the open
# world see one some other way (a store, a return, dup, object_id, equal?, freeze, method_missing, a redefined
# method or initialize, an exception in the callee, a caller that keeps the previous result) and the values and identities
# seen later must be the ones it had. Run it with MRBBC_GC_THRESHOLD=1 too.
class V
  attr_reader :x, :y
  attr_writer :x
  def initialize(x, y)
    @x = x
    @y = y
  end

  def add(o) = V.new(@x + o.x, @y + o.y)
  def scale(k) = V.new(@x * k, @y * k)
  def dot(o) = @x * o.x + @y * o.y

  def pick(f)
    return V.new(@y, @x) if f
    V.new(@x, @y)
  end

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
    b = a.add(d)
    c = b.scale(3)
    e = a.pick(i.odd?)
    s += c.dot(a) + b.x + e.x
    i += 1
  end
  s
end

# the receiver is the slot's previous object, and an argument is another site's
def accum(n)
  acc = V.new(0.0, 0.0)
  d = V.new(0.5, 0.25)
  i = 0
  while i < n
    acc = acc.add(d.scale(0.5))
    i += 1
  end
  acc.to_s
end

# the previous result passed back in
def chain(n)
  b = V.new(1, 1)
  d = V.new(2, 3)
  i = 0
  while i < n
    b = d.add(b)
    i += 1
  end
  b.x + b.y
end

# a global, an array, an ivar and a return keep some of them
class Box
  attr_reader :v
  def put(v)
    @v = v
  end
end

def stores(n)
  keep = []
  box = Box.new
  d = V.new(1, 1)
  s = 0
  i = 0
  while i < n
    a = V.new(i, i)
    b = a.add(d)
    s += b.x
    $g = b if i == 1
    keep << b if i.even?
    box.put(b) if i == 2
    i += 1
  end
  [s, $g.to_s, keep.map(&:to_s), box.v.to_s]
end

def made(i)
  b = V.new(i, 1).add(V.new(1, i))
  b.dot(b)
  b
end

# a variable that keeps the previous result: the site makes heap objects
def prev(n)
  out = []
  d = V.new(1, 0)
  b = V.new(0, 0)
  i = 0
  while i < n
    p = b
    b = d.add(V.new(i, i))
    out << p.x << b.x
    i += 1
  end
  out
end

# dup, freeze, object_id, equal? and to_s on them
def meta(n)
  out = []
  d = V.new(3, 4)
  i = 0
  while i < n
    a = V.new(i, 2)
    b = a.add(d)
    c = b.dup
    c.x = 100
    id = b.object_id
    b.dot(a)
    out << b.x << c.x << (b.object_id == id) << b.equal?(b) << b.equal?(c) << b.to_s
    f = a.scale(2)
    f.freeze
    out << f.frozen? << f.x
    i += 1
  end
  out
end

# values that only the object holds survive collections
class W
  attr_reader :s, :a
  def initialize(s, a)
    @s = s
    @a = a
  end

  def grow(i) = W.new(@s + "x" * i, [i, @a.size])
end

def strings(n)
  w0 = W.new("s", [])
  t = 0
  i = 0
  while i < n
    w = w0.grow(i + 1)
    pad = "pad#{i}" * 3
    t += w.s.size + w.a[0] + w.a[1] + pad.size
    i += 1
  end
  t
end

def build(n)
  return V.new(0, 0) if n == 0
  build(n - 1).add(V.new(n, 1))
end

def deep(n)
  b = build(n)
  b.x * 10 + b.y
end

out = []
out << plain(20)
out << accum(8)
out << chain(6)
out << stores(4)
out << made(3).to_s
out << prev(4)
out << meta(2)
out << strings(6)
out << deep(5)

# callers that do not ask: the main program and a block
d = V.new(1, 1)
out << d.add(d).to_s << [d].map { |e| e.scale(3).to_s }

# an exception in the callee after it took the request, then calls that do not ask
begin
  V.new(1, 1).add(nil)
rescue NoMethodError
  out << :rescued
end
out << d.add(V.new(5, 5)).to_s << plain(3)

# method_missing and respond_to? get them
class V
  def method_missing(name, *args)
    $kept << self
    name
  end
end

def missing(n)
  out = []
  d = V.new(0, 1)
  i = 0
  while i < n
    b = V.new(i, 9).add(d)
    out << b.nope << b.respond_to?(:y) << b.instance_of?(V)
    i += 1
  end
  out
end
$kept = []
out << missing(3) << $kept.map(&:to_s)

# an accessor redefined at run time to keep self: the callee and the caller then hold the heap copy
$kept = []
class V
  def y
    $kept << self
    @y
  end
end

def ident(n)
  out = []
  d = V.new(1, 1)
  i = 0
  while i < n
    a = V.new(i, 1)
    b = d.add(a)
    s = a.dot(b)
    out << s << $kept.last.equal?(b)
    b.x = 50
    out << $kept.last.x
    i += 1
  end
  out
end
out << ident(3) << $kept.size << $kept.map(&:to_s)

# add redefined: one that keeps its operands in the instance it makes, then one that keeps what it made
class V
  def add(o) = V.new(self, o)
end
def nest(n)
  out = []
  d = V.new(7, 8)
  i = 0
  while i < n
    a = V.new(i, i)
    b = a.add(d)
    out << b.x.to_s << b.y.to_s
    i += 1
  end
  out
end
out << nest(2)

class V
  def add(o)
    r = V.new(@x + o.x, 0)
    $kept << r
    r
  end
end
$kept = []
out << plain(3) << $kept.map(&:to_s)

# initialize redefined with another layout
class V
  def initialize(x, y)
    @y = y
    @x = x
    @z = 0
  end

  def add(o) = V.new(@x + o.x, @y + o.y)
end
out << plain(4) << accum(3) << made(2).to_s

f = Fiber.new do
  Fiber.yield plain(2)
  strings(2)
end
out << f.resume << f.resume
out
