# STRUCT_FLOW: programs that break each of its assumptions. Every value read back is used in arithmetic or a call, so a
# member or element typed by the first store alone would give another answer than mruby's. (`class X < S` of a Struct class and
# `class X < Struct.new(...)` turn type flow off altogether.)
class Map
  def check = 1
end
Unk = Struct.new(:x)      # written through a value the flow does not follow
Key = Struct.new(:x, :y)  # []= with a computed key
Snd = Struct.new(:x)      # send
Hsh = Struct.new(:x)      # kept in a Hash
Out = Struct.new(:list)   # to_a and each hand the member's Array out
Dup = Struct.new(:x)      # dup
Re = Struct.new(:x)       # a reader defined again
class Re
  def x = 2.5
end
Ini = Struct.new(:x) do   # initialize of its own
  def initialize(v) = super(v + 0.5)
end
Few = Struct.new(:x, :y)  # a missing argument is nil
Kw = Struct.new(:x)       # keywords
Alias = Struct.new(:x)    # the element leaves its Array: map, find, sort_by, [0, 1], first(n), a splat, multiple assignment
Str = Struct.new(:x)      # the instance as a receiver of Struct's own methods
Arr = Struct.new(:items)  # a member's Array written through another name
Mth = Struct.new(:x) do   # a method of the class that takes an Array
  def fill(list) = list << 2.5
end
Glo = Struct.new(:x)      # a global

def poke(o) = o.x = 2.5
def key = [:x, :y][1 - 1]

r = []
a = Unk.new(1)
poke(a)
r << a.x + 1

k = Key.new(1, 2)
k[key] = 2.5
r << k.x + 1 << k.y + 1

s = Snd.new(1)
s.send(:x=, 2.5)
r << s.x + 1

h = Hsh.new(1)
t = { a: h }
t[:a].x = 2.5
r << h.x + 1

o = Out.new([1])
o.to_a[0] << 2.5
o.each { |v| v << 3.5 }
r << o.list[1] + 1 << o.list[2] + 1

d = Dup.new(1)
e = d.dup
e.x = 2.5
r << d.x + 1 << e.x + 1

r << Re.new(1).x + 1
r << Ini.new(1).x + 1

f = Few.new(1)
r << f.x + 1 << f.y.nil? << f.y.to_a
g = Kw.new(x: 1)
r << g.x.class.to_s

list = []
list << Alias.new(1) << Alias.new(2) << Alias.new(3) << Alias.new(4) << Alias.new(5) << Alias.new(6) << Alias.new(7)
list.map { |v| v }[0].x = 2.5
list.find { |v| v.x == 2 }.x = 2.5
list.sort_by { |v| v.x }[2].x = 2.5
list[3, 1][0].x = 2.5
list.last(3)[0].x = 2.5
[*list][5].x = 2.5
_, _, _, _, _, _, z = list
z.x = 2.5
list.each { |v| r << v.x + 1 }

c = Str.new(1)
cs = [c]
r << (c == Str.new(1)) << c.inspect << c.to_a[0] + 1 << cs.include?(Str.new(1))

items = [1]
q = Arr.new(items)
items << 2.5
r << q.items[1] + 1

own = [1]
Mth.new(own).fill(own)
r << own[1] + 1

$g = Glo.new(1)
$g.x = 2.5
r << $g.x + 1

m = [1]
held = Arr.new(m)
held.items.push(4.5)
r << m[1] + 1

w = [Unk.new(1)]
w.each { |v| poke(v) }
r << w[0].x + 1

n = []
n << Unk.new(1)
n.each_with_index { |v, i| n[i] = Dup.new(2.5) }
r << n[0].x + 1
r
