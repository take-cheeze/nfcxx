# Return slots past the last act (sret_more, sret_late_ok, sret_ask): a callee whose new is used before it returns it
# (`r = V.new(...); r.half!; r`) and a callee that returns another producer's result (`def add(o) = sum(o)`) make the
# instance in the slot of their caller. Each case lets the open world see one some other way (a store, a redefined method
# that keeps the instance or its receiver, method_missing, an exception after the new, a caller that does not ask, the
# slot's previous object as the receiver or the argument) and the values and identities seen later must be the ones it
# had. Run it with MRBBC_GC_THRESHOLD=1 too.
class V
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end

  def half!
    @x = @x / 2
    @y = @y / 2
    nil
  end

  def bump!(k)
    @x += k
    nil
  end

  def sum(o) = V.new(@x + o.x, @y + o.y)
  def add(o) = sum(o)
  def add2(o) = add(o)
  def +(o) = add2(o)

  def mid(o)
    r = V.new(@x + o.x, @y + o.y)
    r.half!
    r.bump!(1)
    r
  end

  def dot(o) = @x * o.x + @y * o.y

  def to_s
    "(#{@x},#{@y})"
  end
end

def plain(n)
  s = 0
  d = V.new(2, 4)
  i = 0
  while i < n
    a = V.new(i, 1)
    b = a.mid(d)
    c = a.add2(d)
    e = a + d
    s += b.dot(c) + b.x + e.y
    i += 1
  end
  s
end

# the slot's previous object is the receiver, then the argument
def accum(n)
  acc = V.new(0, 0)
  d = V.new(2, 4)
  i = 0
  while i < n
    acc = acc.add(d)
    acc = acc.mid(d)
    acc = d.mid(acc)
    acc = d.add2(acc)
    i += 1
  end
  acc.to_s
end

# a caller that does not ask: the main program and a block
top = V.new(1, 1).mid(V.new(3, 3))
blk = [1, 2].map { |k| V.new(k, k).add2(V.new(1, 1)).to_s }

# a store of the result keeps it on the heap
def stores(n)
  keep = []
  d = V.new(2, 2)
  i = 0
  while i < n
    m = V.new(i, i).mid(d)
    keep << m if i == 1
    i += 1
  end
  keep.map(&:to_s)
end

# an exception after the new, in the callee
class Bad < V
  def half!
    raise ArgumentError, "odd" if @x.odd?
    super
  end
end

def raising(n)
  out = []
  d = V.new(1, 0)
  i = 0
  while i < n
    begin
      out << step(Bad.new(i, i), d)
    rescue ArgumentError => e
      out << e.message
    end
    i += 1
  end
  out
end

def step(a, d)
  b = a.mid(d)
  b.x + b.y
end

out = []
out << plain(4) << accum(3) << top.to_s << blk << stores(3) << raising(4)

# half! redefined to keep its receiver: the callee moves the instance to the heap before it returns it
$kept = []
class V
  def half!
    $kept << self
    @y = @y / 2
    nil
  end
end
def kept(n)
  d = V.new(2, 4)
  r = []
  i = 0
  while i < n
    m = V.new(i, i).mid(d)
    r << m.equal?($kept.last) << m.x
    i += 1
  end
  r + $kept.map(&:to_s)
end
out << kept(3) << plain(2) << accum(2)

# sum redefined to return its receiver, and method_missing in the callee after the new
class V
  def sum(o) = self
  def mid(o)
    r = V.new(@x + o.x, @y + o.y)
    r.nope(1)
    r
  end

  def method_missing(name, *args)
    $mm = [name, @x, @y]
    nil
  end
end
out << plain(2) << accum(2) << $mm
out
