# Floats kept in doubles across calls: temporaries across GETIDX and sends, locals across sends and returns, a method that
# returns its Float unboxed to an operator, instance variables that hold an unboxed Float, and the open world around them
class V
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end
  def add(o) = V.new(@x + o.x, @y + o.y)
  def scale(s) = V.new(@x * s, @y * s)
  def dot(o) = @x * o.x + @y * o.y
  def norm2 = dot(self)
  def bump(d)
    @x = @x + d
    @y = @y * 2.0
    self
  end
end
r = []
# temporaries across an index and a send, a local across a block-free send, a return of a local
w = [0.5, 1.5, 2.5]
s = 0.0
j = 0
while j < 3
  s += 0.5 * j * w[j]
  j += 1
end
r << s
# the unboxed return taken by an operator, by a local, by a comparison and as a value
a = V.new(1.5, 2.0)
b = a.scale(0.5).add(a)
r << b.x << b.y << a.dot(b) + 1.0 << (a.dot(b) > 3.0) << a.norm2 << [a.dot(b)]
t = 0.0
i = 0
while i < 4
  t += a.dot(b)
  i += 1
end
r << t
# identity: a Float read twice from an instance variable is the same object
c = a.add(b)
cx = c.x
r << cx.equal?(c.x) << (c.x.object_id == cx.object_id)
# instance variables set from unboxed values, read by every path
d = V.new(0.25, 0.75).bump(1.0)
r << d.x << d.y << d.dup.x << d.clone.y
f = a.add(b).freeze
r << f.frozen? << f.x
# a dup shares the box of a value read before, as mruby's immediate Float is the same
g = a.scale(3.0)
gd = g.dup
r << g.x.equal?(gd.x)
# mixed with Integers and other values
h = V.new(1, 2).add(V.new(0.5, 0.25))
r << h.x << h.y
r << V.new("a", "b").add(V.new("c", "d")).x
r << V.new(1, 2).dot(V.new(3, 4))
# the open world: a redefined dot, initialize and Float#+ are seen
class V
  def dot(o) = (@x * o.x + @y * o.y).to_s
end
r << a.dot(b)
class V
  def dot(o) = @x * o.x - @y * o.y
end
r << a.dot(b) * 2.0
class Float
  def +(o) = 42.0
end
r << a.dot(b) + 1.0 << V.new(1.0, 2.0).add(V.new(3.0, 4.0)).x
r
