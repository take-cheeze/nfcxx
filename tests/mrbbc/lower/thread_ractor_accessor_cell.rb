# ACCESSOR_CELL (RT_CFLAGS="-DMRBBC_THREADS=1 -pthread" MRBBC_LOWER_FLAGS="--thread-state"): the inlined sites of one
# accessor share a cache cell. Readers and writers of the same names on classes with other layouts, read at one site
# and at many, of objects in turn, of subclasses whose variables are in other places, of an object whose variable is not
# set yet or was given by another site, and of a String's and an Array's subclass; in the starting thread and in eight
# Ractors at once. The .want is CRuby 4.0's of the same work done in turn.
class Sec
  attr_accessor :name, :size, :addr
  def initialize(n, s); @name = n; @size = s; @addr = 0; end
end
class Out
  attr_accessor :addr, :size, :name
  def initialize(n); @addr = 7; @size = 0; @name = n; end
end
class Sym
  attr_reader :name, :value
  attr_writer :value
  attr_accessor :size
  def initialize(n, v); @value = v; @name = n; end
end
class Wide < Sec
  attr_accessor :extra
  def initialize(n, s); @extra = [n]; super; end
end
class Late
  attr_accessor :size, :name
end
class Text < String
  attr_accessor :size2, :name
end
class Row < Array
  attr_accessor :name
end
def sum_sizes(list)
  t = 0
  list.each { |x| t += x.size.to_i }
  t
end
def pairs(a, b, n)
  t = 0
  n.times do |i|
    t += a.size + b.size
    a.size = a.size + 1 if i % 3 == 0
    b.size = b.size + 2 if i % 5 == 0
  end
  [t, a.size, b.size, a.name, b.name]
end
def names(list) = list.map { |x| x.name }.join(",")
def work(seed)
  secs = (0...6).map { |i| (i + seed) % 3 == 0 ? Wide.new("w#{i}", i + seed) : Sec.new("s#{i}", 2 * i + seed) }
  outs = (0...3).map { |i| Out.new("o#{i}") }
  syms = (0...5).map { |i| Sym.new("y#{i}", i * seed) }
  late = Late.new
  text = Text.new("abc")
  text.name = "t#{seed}"
  row = Row.new([1, 2])
  row.name = "r#{seed}"
  mixed = []
  6.times { |i| mixed << secs[i] << outs[i % 3] << syms[i % 5] }
  mixed << late << text << row
  r = []
  r << sum_sizes(secs) << sum_sizes(outs) << sum_sizes(mixed[0, 18])
  r << late.size.inspect << late.name.inspect
  late.size = seed
  late.name = "late"
  r << sum_sizes([late, secs[0], late, outs[0], late])
  r << pairs(secs[0], secs[1], 20) << pairs(secs[2], outs[0], 20) << pairs(outs[1], outs[2], 9) << pairs(late, secs[3], 7)
  secs.each_with_index { |s, i| s.addr = 16 * i; outs[i % 3].addr += s.addr }
  r << secs.map { |s| s.addr } << outs.map { |o| o.addr }
  syms.each { |y| y.value = y.value + 1; y.size = y.value }
  r << syms.map { |y| [y.name, y.value, y.size] }
  r << names(mixed) << text.size << text.size2.inspect << row.size
  r << secs.select { |s| s.is_a?(Wide) }.map { |w| w.extra }
  r
end
out = [work(1), work(4)]
if defined?(ThreadRactor)
  rs = (0...8).map { |k| ThreadRactor.new { work(k) } }
  rs.each { |x| out << ThreadRactor.value_of(x) }
else
  8.times { |k| out << work(k) }
end
out << work(2)
out
