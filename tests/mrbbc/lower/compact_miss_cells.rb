# COMPACT: a send's cell keeps that a class (Foo.new) or a plain object (o.frozen?) has no method of the name, a literal
# Symbol is a load of a word made at the start, respond_to? keeps its answers by class, and a first set of an instance
# variable goes to its slot. Each is followed by a definition that ends what was kept.
class Point
  attr_reader :x
  def initialize(x)
    @x = x
  end
end
class Loud
  def initialize(n)
    @n = n
  end

  def raise(*args)
    "raise of #{args.inspect} #{@n}"
  end

  def go(k)
    raise(:"loud#{k}", k)
  end
end
class Quiet
  def go(k)
    raise ArgumentError, "quiet #{k}" if k > 1
    :fine
  end
end
class Missing
  def respond_to_missing?(name, all)
    name == :later && $later
  end

  def method_missing(name, *args)
    [:missing, name, args]
  end
end
class Row
  def initialize
    @cells = []
  end

  def []=(at, v)
    @cells << [at, v]
  end
  attr_reader :cells
end

$out = []
def make(c, n)
  o = c.new(n)
  o.x
end
3.times { |i| $out << make(Point, i) }
class Point
  def self.new(n)
    o = allocate
    o.set(n * 100)
    o
  end

  def set(n)
    @x = n
    self
  end
end
3.times { |i| $out << make(Point, i) }

def blank(o)
  o.nil?
end
q = Quiet.new
2.times { $out << blank(q) }
class Quiet
  def nil?
    :own
  end
end
2.times { $out << blank(q) }

def can(o, name)
  o.respond_to?(name)
end
2.times { $out << can(q, :go) << can(q, :jump) }
class Quiet
  def jump
    1
  end
end
2.times { $out << can(q, :go) << can(q, :jump) }
def q.fly
  2
end
$out << can(q, :fly) << can(Quiet.new, :fly)
m = Missing.new
$later = false
$out << can(m, :later)
$later = true
$out << can(m, :later)
class Quiet
  private :jump
end
$out << can(q, :jump) << q.respond_to?(:jump, true)

$out << Loud.new(5).go(1) << q.go(1)
begin
  q.go(2)
rescue ArgumentError => e
  $out << e.message
end
def miss(o)
  o.anything(1)
end
2.times { $out << miss(m) }

frozen = Point.new(1).freeze
begin
  frozen.set(3)
rescue => e
  $out << e.class
end
a = [1, 2, 3]
r = Row.new
[a, r].each { |t| t[1] = :b }
a[5] = :e
$out << a << r.cells
syms = [:x, :"a b", :+, :x]
$out << syms << (syms[0].equal?(syms[3])) << { x: 1, "a b": 2 }[:"a b"]
# a builtin of self's whose name another class defines: self's own method, or the builtin
class Taker
  def self.attr_accessor(*names)
    $out << [:taken, names]
  end
  attr_accessor :foo, :bar
end
class Plain
  attr_accessor :foo
  def rand
    :own
  end

  def go
    [rand, raise_it]
  end

  def raise_it
    raise "plain"
  rescue RuntimeError => e
    e.message
  end
end
t = Plain.new
t.foo = 4
$out << t.foo << t.go
def top_raise
  raise IndexError, "top"
end
begin
  top_raise
rescue IndexError => e
  $out << e.message
end
$out
