# Objects that do not escape (esc_plan, mrbbc_new_simple, mrbbc_obj_dead): the instances a method makes and drops are
# reused by the next new of their class, and only those. Each case keeps or exposes an instance some other way (an alias, a
# global, an array, an ivar, a method that keeps its argument, a redefinition, method_missing, dup, freeze, object_id, a
# subclass, an exception), and the values seen later must be the ones it had.
class V
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end

  def add(o)
    V.new(@x + o.x, @y + o.y)
  end

  def scale(k)
    V.new(@x * k, @y * k)
  end

  def dot(o)
    @x * o.x + @y * o.y
  end

  def keep(o)
    $kept << o
    V.new(@x, @y)
  end

  def remember
    @last = V.new(@x + 1, @y + 1)
  end

  def me
    self
  end

  def to_s
    "(#{@x},#{@y})"
  end
end

class W < V
end

$kept = []

def sum_loop(n)
  acc = V.new(0, 0)
  i = 0
  while i < n
    acc = acc.add(V.new(i, 1).scale(2))
    i += 1
  end
  acc
end

def kept_loop(n)
  acc = V.new(0, 0)
  i = 0
  while i < n
    acc = acc.keep(V.new(i, i))
    i += 1
  end
  acc
end

def alias_loop(n)
  first = nil
  acc = V.new(1, 1)
  i = 0
  while i < n
    first = acc if i == 1
    acc = acc.add(V.new(1, 0))
    i += 1
  end
  [first.to_s, acc.to_s]
end

def global_loop(n)
  acc = V.new(0, 0)
  i = 0
  while i < n
    t = V.new(i, 0)
    $g = t if i == 2
    acc = acc.add(t)
    i += 1
  end
  acc
end

def array_loop(n)
  a = []
  acc = V.new(0, 0)
  i = 0
  while i < n
    t = V.new(i, i)
    a << t
    acc = acc.add(t)
    i += 1
  end
  a.map(&:to_s).join
end

def ivar_loop(n)
  holder = V.new(5, 5)
  r = nil
  i = 0
  while i < n
    r = holder.remember
    holder.add(V.new(0, 0))
    i += 1
  end
  r.to_s
end

def self_loop(n)
  v = V.new(3, 4)
  i = 0
  w = nil
  while i < n
    w = v.me
    V.new(9, 9).add(V.new(1, 1))
    i += 1
  end
  [v.to_s, w.to_s, v.equal?(w)]
end

def dup_loop(n)
  out = []
  i = 0
  while i < n
    t = V.new(i, -i)
    out << t.dup
    V.new(7, 7).add(V.new(7, 7))
    i += 1
  end
  out.map(&:to_s).join
end

def frozen_loop(n)
  f = nil
  i = 0
  while i < n
    t = V.new(i, i)
    t.freeze
    f = t if i == 1
    V.new(0, 0).add(V.new(0, 0))
    i += 1
  end
  [f.to_s, f.frozen?]
end

def id_loop(n)
  ids = []
  i = 0
  while i < n
    t = V.new(i, i)
    id = t.object_id
    u = V.new(0, 0).add(V.new(0, 0))
    ids << (u.object_id != id) << (t.object_id == id) << t.x
    i += 1
  end
  ids
end

def sub_loop(n)
  acc = W.new(0, 0)
  i = 0
  while i < n
    acc = acc.add(W.new(i, 1))
    i += 1
  end
  [acc.class, acc.to_s]
end

def raise_loop(n)
  acc = V.new(0, 0)
  i = 0
  while i < n
    begin
      t = V.new(i, i)
      raise "x" if i == 2
      acc = acc.add(t)
    rescue
      acc = acc.add(V.new(100, 100))
    end
    i += 1
  end
  acc.to_s
end

out = []
out << sum_loop(50).to_s
out << kept_loop(5).to_s << $kept.map(&:to_s).join
out << alias_loop(5)
out << global_loop(5).to_s << $g.to_s
out << array_loop(4)
out << ivar_loop(3)
out << self_loop(3)
out << dup_loop(3)
out << frozen_loop(3)
out << id_loop(4)
out << sub_loop(4)
out << raise_loop(4)

# a method redefined at run time keeps what it is passed
class V
  def add(o)
    $kept << o
    V.new(@x + o.x, @y + o.y)
  end
end
$kept = []
out << sum_loop(3).to_s << $kept.map(&:to_s).join

# define_method, and an initialize redefined at run time
class V
  define_method(:add) do |o|
    $kept << o
    V.new(x + o.x, y + o.y)
  end
end
$kept = []
out << sum_loop(3).to_s << $kept.map(&:to_s).join

class V
  def initialize(x, y)
    @x = x * 10
    @y = y
    @z = 1
  end
end
out << sum_loop(3).to_s

# method_missing gets the instance
class M
  def method_missing(name, *args)
    $kept << args[0]
    V.new(0, 0)
  end
end

def mm_loop(n)
  m = M.new
  i = 0
  while i < n
    m.grab(V.new(i, 2))
    V.new(0, 0).scale(1)
    i += 1
  end
end
$kept = []
mm_loop(3)
out << $kept.map(&:to_s).join
out
