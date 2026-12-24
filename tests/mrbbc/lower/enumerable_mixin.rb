# a class that includes Enumerable, and a Struct, have its methods over their each
class V
  include Enumerable
  def initialize(*a) = @a = a
  def each
    @a.each { |x| yield x }
    self
  end
end
P = Struct.new(:a, :b)
K = Struct.new(:a, :b, keyword_init: true)
v = V.new(3, 1, 2)
r = []
s = P.new(5, 6)
pairs = []
s.each_pair { |k, x| pairs << [k, x] }
e = Enumerator.new(3) { |y| y << 1; y << 2 }
[v.map { |x| x * 2 }, v.sort, v.include?(2), v.min, v.max, v.sum, v.first, v.first(2), v.to_a, v.inject(:+), v.select(&:odd?),
 v.reduce(0) { |a, x| a + x }, v.sort_by { |x| -x }, v.each_slice(2).to_a, v.each_with_index.to_a, v.reverse_each { |x| r << x }.class, r,
 v.each_with_object([]) { |x, a| a << x }, v.partition { |x| x > 1 }, v.count, v.min_by { |x| -x }, v.zip([1, 2, 3]), v.lazy.map { |x| x + 1 }.to_a,
 v.none?, v.tally, v.group_by(&:odd?), v.each_entry.to_a, v.is_a?(Enumerable), v.public_send(:map) { |x| x },
 s.map { |x| x + 1 }, s.sum, s.values, s.size, s.dig(:a), s.values_at(1), s.to_h { |k, x| [k, x] }, s.each.to_a, pairs, s.select(&:even?),
 K.new(a: 1).to_a, K.keyword_init?, P.keyword_init?, e.size, e.next, e.to_a]
