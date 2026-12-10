# Objects kept on the stack (stk_plan, mrbbc_new_stack, mrbbc_stk_escape, mrbbc_stk_fix): an instance that a method only
# passes to accessors and to methods that only read it is made in a slot of the method's C frame. Each case lets the open
# world see one some other way (an accessor or a method redefined at run time, method_missing, a global, an array, a
# return, an ivar, dup, freeze, object_id, equal?, a new instance variable, another class at the same slot), and the
# values and identities seen later must be the ones it had. Run it with MRBBC_GC_THRESHOLD=1 too.
class V
  attr_reader :x, :y
  attr_writer :x
  def initialize(x, y)
    @x = x
    @y = y
  end

  def dot(o)
    @x * o.x + @y * o.y
  end

  def len2
    @x * @x + @y * @y
  end

  def bump
    @y = @y + 1
  end

  def tag
    @t = 7
  end

  def t
    @t
  end

  def to_s
    "(#{@x},#{@y})"
  end
end

def plain(n)
  s = 0
  i = 0
  while i < n
    a = V.new(i, 1)
    b = V.new(2, i)
    s += a.dot(b) + a.len2 + b.x + b.dot(b)
    i += 1
  end
  s
end

# a writer, a method that writes self's instance variables, and one that adds an instance variable
def writes(n)
  out = []
  i = 0
  while i < n
    a = V.new(i, 0)
    a.x = i * 10
    a.bump
    a.tag if i.odd?
    out << a.x + a.y << a.t
    i += 1
  end
  out
end

# a global, an array, a return and an ivar keep some of them
def stores(n)
  keep = []
  i = 0
  while i < n
    a = V.new(i, i + 1)
    s = a.len2
    $g = a if i == 1
    keep << a if i.even?
    i += 1
  end
  [s, $g.to_s, keep.map(&:to_s)]
end

def made(i)
  v = V.new(i, -i)
  v.len2
  v
end

class Box
  attr_reader :v
  def put(v)
    @v = v
  end
end

def boxed(n)
  box = Box.new
  i = 0
  while i < n
    a = V.new(i, 3)
    a.len2
    box.put(a) if i == 2
    i += 1
  end
  box.v.to_s
end

# dup, freeze, object_id, equal? and to_s on them
def meta(n)
  out = []
  i = 0
  while i < n
    a = V.new(i, 2)
    b = V.new(5, 5)
    d = a.dup
    d.x = 100
    id = b.object_id
    b.dot(a)
    out << a.x << d.x << (b.object_id == id) << a.equal?(a) << a.equal?(d) << a.to_s
    c = V.new(1, 1)
    c.freeze
    out << c.frozen?
    i += 1
  end
  out
end

# another class at the same slot, with its instance variables in another order, and two methods whose slots may share an
# address
class A
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end
end

class B
  attr_reader :x, :y
  def initialize(y, x)
    @y = y
    @x = x
  end
end

def either(n)
  out = []
  i = 0
  while i < n
    k = i.even? ? A : B
    v = k.new(i, 100 + i)
    out << v.x << v.y
    i += 1
  end
  out
end

def fa(i)
  v = A.new(i, 1)
  v.x * 10 + v.y
end

def fb(i)
  v = B.new(2, i)
  v.x * 10 + v.y
end

def alternate(n)
  s = []
  i = 0
  while i < n
    s << fa(i) << fb(i)
    i += 1
  end
  s
end

# values that only the object holds survive collections
def strings(n)
  s = 0
  i = 0
  while i < n
    a = V.new("s" * (i + 1), [i, i])
    t = "pad#{i}" * 3
    s += a.x.size + a.y[1] + t.size
    i += 1
  end
  s
end

def floats(n)
  s = 0.0
  i = 0
  while i < n
    a = V.new(i * 0.5, 2.5 * i)
    b = V.new(1.5, 0.25)
    s += a.dot(b) + b.len2
    i += 1
  end
  s
end

def deep(n)
  v = V.new(n, n)
  return v.len2 if n == 0
  deep(n - 1) + v.len2 + v.x
end

out = []
out << plain(20)
out << writes(4)
out << stores(4)
out << made(3).to_s
out << boxed(4)
out << meta(2)
out << either(4)
out << alternate(3)
out << strings(5)
out << floats(4)
out << deep(5)

# an accessor redefined at run time: the method that reads it (dot) gets the object moved to the heap before the new
# reader sees it, and its caller then holds the copy
$kept = []
class V
  def x
    $kept << self
    @x
  end
end

def ident(n)
  out = []
  i = 0
  while i < n
    a = V.new(i, 1)
    b = V.new(3, 4)
    s = b.dot(a)
    out << s << $kept.last.equal?(a)
    a.x = 50
    out << $kept.last.x
    i += 1
  end
  out
end
out << ident(3) << $kept.size << $kept.map(&:to_s)
out << plain(3)

# a method that read it redefined to keep it
$kept = []
class V
  def len2
    $kept << self
    @x
  end

  def dot(o)
    $kept << o
    0
  end
end
out << plain(4) << $kept.map(&:to_s)

# method_missing, respond_to? and instance_of? get them
class V
  def method_missing(name, *args)
    $kept << self
    name
  end
end

def missing(n)
  out = []
  i = 0
  while i < n
    a = V.new(i, 9)
    out << a.nope << a.respond_to?(:y) << a.instance_of?(V)
    i += 1
  end
  out
end
$kept = []
out << missing(3) << $kept.map(&:to_s)

f = Fiber.new do
  Fiber.yield plain(2)
  strings(2)
end
out << f.resume << f.resume
out
