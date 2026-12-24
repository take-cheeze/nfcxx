# A blockless select, reject, filter_map or flat_map (and their aliases) is an Enumerator whose block picks the values.
class W
  def initialize(a) = @a = a
  def select(&b) = b ? @a.select(&b) : :own
end

def picked(xs)
  return xs.select unless block_given?
  xs.select { |x| yield x }
end

def second(e) = e.each_with_index { |_, i| i == 1 }

o = []
e = [1, 2, 3, 4].select
o << e.class << e.inspect << e.size << e.next << e.next
o << e.each { |x| x.even? } << e.with_index { |_, i| i > 1 } << e.to_a
o << [1, 2, 3, 4].reject.each { |x| x.even? } << (1..5).filter_map.with_index { |x, i| x * i if i > 1 }
f = (1..5).filter_map
o << f.inspect << f.size << f.each { |x| x if x > 3 }
o << [3, 4].select.with_object([]) { |x, m| m << x } << second([5, 6, 7].filter) << second([5, 6].reject)
o << [1, 2].select.map { |x| x + 1 } << [1, 2, 3].select.each { |x| break x * 10 if x == 2 }
w = [4, 5].each_with_index.select
o << w.size << w.inspect << w.each { |x, i| i > 0 } << [4, 5].each_slice(1).reject.to_a
o << [1, 2, 3].to_enum(:select).each { |x| x > 1 } << [4, 5].each_with_index.select.to_a
h = { a: 1, b: 2 }
s = h.select
o << s.size << s.next << s.each { |_, v| v > 1 }.to_a << s.each { |k, v| v > 1 }.class
o << h.reject.with_index { |(_, _), i| i == 0 }.to_a << h.filter_map.each { |k, v| k if v > 1 } << h.find_all.each { |_, v| v > 1 }
g = [[1, 2], [3]].flat_map
o << g.each { |x| x } << g.with_index { |x, i| [i, x] } << [1, [2, 3]].collect_concat.inspect
c = [1, 2].collect
o << c.with_index(5) { |x, i| x * i } << c.inspect
o << W.new([1]).select << W.new([1, 2]).select { |x| x > 1 }
p1 = picked([1, 2, 3])
o << p1.next << p1.each { |x| x > 1 } << picked([1, 2, 3]) { |x| x < 3 }
o
