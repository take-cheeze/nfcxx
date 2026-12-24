# super to a core class's builtin: Array#initialize, a define_method body, an aliased method, a module String, Array and Hash
# subclasses share, and a super inside a block
$out = []
def note(*v) = $out << v

class Grid < Array
  attr_reader :w
  def initialize(w, h)
    @w = w
    super(w * h, 0)
  end
end
class Squares < Array
  def initialize(n)
    super(n) { |i| i * i }
  end
end
class Copy < Array
  def initialize(from)
    super
    self << :end
  end
end
class Bare < Array
  def initialize(*)
    super()
    push(1)
  end
end
g = Grid.new(2, 3)
g[1] = 5
note g, g.w, g.size, Squares.new(4), Copy.new([1, 2]), Copy.new(2), Bare.new(7, 8)

class Dyn < Array
  define_method(:[]) { |i| [super(i)] }
  define_method(:push) { |v| super(v + 1) }
  def old = 1
  alias length2 size
end
d = Dyn.new
d.push(1)
d.push(2)
note d.size, d[0], d.length2, d.length

module Say
  def size = super + 0.5
  def [](k) = [super]
  def empty? = [super]
end
class S1 < String
  include Say
  def size = super * 2
end
class A1 < Array
  include Say
  def size = super * 2
end
class H1 < Hash
  prepend Say
  def size = super * 2
end
a = A1.new
a << 1
h = H1.new
h[:x] = 2
note S1.new("abc").size, a.size, a[0], a.empty?, h.size, h[:x], h.empty?

class InBlock < Array
  def first(n = 1)
    [1].map { |x| super(n) + [x] }
  end
  def last
    r = nil
    [1, 2].each { |x| r = [x, super()] }
    r
  end
  def map(&b)
    super(&:to_s) + super(&b)
  end
end
b = InBlock.new
b << 7 << 8
note b.first(1), b.first(2), b.last, b.map { |x| x + 1 }

class Guard < Array
  def fetch(i, d = nil)
    super(i)
  rescue IndexError => e
    [:rescued, d, self.fetch2(0)]
  end
  def fetch2(i) = self[i]
  def [](i) = i > 5 ? raise("far") : super
end
q = Guard.new
q << 3
note q.fetch(0), q.fetch(4, 1), q[0], (q[9] rescue $!.message), q[0]

# classes named by a path, and a block of the super that yields to the method's own block
module Out
  class Mid < Array; end
end
class Out::Row < Array
  def size = super + 1
  def map = super { |x| yield(x) + 1 }
end
class Out::Sub < Out::Row
  def first = [super]
end
class Out::Third < Out::Mid
  def group_by = super
  def each_slice(*a) = super { |x| yield x.sum }
  def reject = super() { |x| yield(x) }
end
o = Out::Sub.new
o << 4
note o.size, o.map { |x| x * 2 }, o.first
t = Out::Third.new
t << 1 << 2
sums = []
t.each_slice(1) { |x| sums << x }
note t.group_by { |x| x.odd? }.size, sums, t.reject { |x| x > 1 }

$out.map(&:inspect).join("\n")
