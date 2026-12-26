# PACKED_STRUCT arrays and views with what could break them: one call site of [], []=, size, each, each_with_index and to_a
# whose receivers are packed arrays, Arrays, Hashes, a Set and program objects with methods of those names; a member's site
# that sees views, ordinary instances and other classes; members changed under a reader by an array's []= ; sends of computed
# names; and a program's own array, view and array_from (a class method, a subclass's, an instance's, method_missing's).
P = Struct.packed(name: :u32, w: :f64)
Only = Struct.packed(x: :i16) # (no instance of its own is ever made)
S = Struct.new(:name, :w)
class Bag
  attr_accessor :name, :w
  def initialize(*xs) = (@xs = xs; @name = 3; @w = 3.0)
  def [](i) = [:bag, @xs[i]]
  def []=(i, v)
    @xs[i] = [:set, v]
  end
  def size = -1
  def length = -2
  def to_a = [:bag_a]
  def each
    yield :bag_each
    self
  end
  def each_with_index
    yield :bag_ewi, 0
    self
  end
  def array(n) = [:own_array, n]
  def view(s, o = 1) = [:own_view, s, o]
  def self.array_from(*a) = a
end
class Mine < P
  def self.array(n) = [:mine, super(n + 1)]
  def name = super + 1000
end
class Ghost
  def method_missing(m, *a, &b) = [m, a.size, b.nil?]
  def respond_to_missing?(*) = true
end
def walk(x)
  got = [x.size, x.to_a.size]
  x.each { |e| got << e.class }
  x.each_with_index { |e, i| got << i }
  got << x[1].class
  got
end
def put(x, i, v)
  x[i] = v
  x[i]
end
def bump(x)
  x.name += 1
  x.w = x.w + 0.5
  [x.name, x.w]
end
def twice(v, arr, o)
  a = v.name
  arr[0] = o
  b = v.name
  o.name += 1
  arr[0] = o
  [a, b, v.name, v[:name], v[0]]
end
def total(arr)
  t = 0
  i = 0
  while i < arr.size
    r = arr[i]
    t += r.name
    r.name = t
    i += 1
  end
  t
end
pa = P.array(2)
out = []
3.times { [pa, [1, 2], {a: 1, 1 => 2}, Bag.new(1, 2), Mine.array_from("\1" * 32)].each { |x| out << walk(x) } }
pr = P.new(5, 5.0)
2.times { [pa, [0, 0], {1 => 0}, Bag.new(1, 2)].each { |x| out << put(x, 1, pr) } }
objs = [pa[0], S.new(2, 2.0), P.new(5, 5.0), Bag.new, pa[1], pa[0], Mine.array_from("\0" * 16)[0], P.view(("\0" * 16).freeze).dup]
2.times { out << objs.map { |o| bump(o) } }
out << [pa[0], pa[1]]
out << twice(pa[0], pa, P.new(70, 7))
q = P.array(5)
q.each_with_index { |x, i| x.name = i + 1 }
out << [total(q), q.to_a.map(&:name)]
# computed names, reflection
names = [:size, :length, :to_a, :to_bytes]
out << names.map { |n| x = pa.public_send(n); x.is_a?(Integer) ? x : x.size }
out << [pa.send([:"[]"][0], 1), P.send([:array][0], 3).size, pa.respond_to?(names[0]), pa.respond_to?(:map)]
m = pa.method(:size)
out << m.call
z = Only.array(3)
z[1].x = -7
out << [z[1], z[1].x, z.to_a.map(&:x), Only.view("\5\0".freeze).x, z.to_bytes.bytesize]
# the program's own names
out << [Bag.new.array(2), Bag.new.view("s"), Bag.array_from(1, 2, 3)]
mine = Mine.array(1)
out << [mine[0], mine[1].size, mine[1][0].name, mine[1][0].class]
[Ghost.new, Ghost.new].each { |g| out << [g.array(1), g.view("a", 2), g.array_from(1, 2, 3), g.view("a")] }
[[1, 2], "str", 5, nil, S].each do |x|
  out << [(x.array(1) rescue $!.class), (x.view("s") rescue $!.class), (x.array_from("s") rescue $!.class)]
end
def pa.size = :single
out << [pa.size, pa.length, P.array(1).size]
out << [P.array(1) == P.array(1), pa == pa, [pa].include?(pa), {pa => 1}[pa]]
out
