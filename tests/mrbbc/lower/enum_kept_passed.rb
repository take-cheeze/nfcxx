# a blockless each, each_with_index or map that is returned, passed on, or kept outside a local is an Enumerator (kept_enum_site)
class StopIteration < IndexError; end
def it; [3, 1, 2].each; end
def mp; [1, 2].map; end
def a1(x) = x ? [1, 2].each : nil
def a2(o, x) = [o, x]
def a3(k:) = k
class Q
  attr_accessor :e
  def map = 7
  def each = 8
  def run = [map, each]
  def fwd(o) = o.map
end
class C
  def initialize(a); @a = a; end
  def each; return @a.each unless block_given?; @a.each { |x| yield x }; self; end
  def keep; @e = @a.each; @e.next; end
end
q = Q.new
q.e = [9].each
$g = [3].each
i = 0
s = { k: [6].map, "z" => [7].each_with_index }
w = proc { [4].each }
e = it
r = [e.class, e.next, e.next, e.size, it.inspect, "#{it}"[0, 13], it.is_a?(Array), mp.inspect, [1].each_with_index.class, [1].to_enum(:each_slice, 2).inspect]
r << mp.with_index { |x, i| x * i } << a1(true).next << a1(nil) << a2([5].each, 1)[0].next << a2(1, [5].map)[1].next << a3(k: [2].each).next
r << q.e.next << $g.next << [[1, 2].each, [3].map].map { |x| x.class } << [1, 2].map { |x| [x].each }.map(&:next) << w.call.next
r << s[:k].next << s["z"].next << q.run << q.fwd(q) << [q.map, q.each] << a2(q.map, q.each) << [1, *[2, 3].each] << (i == 0 ? [8].each : [1]).next
c = C.new([7, 8])
r << c.each.next << c.each.class << c.keep
r << it.select { |x| x > 1 } << it.sort << it.first << it.first(2) << it.include?(2) << it.sum << it.inject { |a, b| a + b } << it.each_with_index.to_a
r << it.with_index(1).to_a << it.each_slice(2).to_a << it.find { |x| x == 1 } << it.to_a << it.map(&:to_s) << it.each { |x| x }
r << it.each_with_index { |x, i| x } << it.with_index { |x, i| x } << [5].each_with_index.each_with_index { |x, i| x }
a, b = *it
r << [a, b] << [*it] << it.zip([1, 2, 3]) << it.min << it.reduce(:+)
r
