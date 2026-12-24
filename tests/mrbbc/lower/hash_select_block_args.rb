# select, filter and reject of a Hash give the block the key and the value as two arguments, as CRuby does (mruby gives the
# pair): |x| is the key, |*a| both, a lambda takes two. find_all, map and any? give the pair.
def through(h, &b) = h.select(&b)

def inline_loops(h)
  [h.select { |x| x == :a }.to_a, h.filter { |x| x == :b }.to_a, h.reject { |x| x == :a }.to_a,
   h.select { |*a| a == [:a, 1] }.to_a, h.select { |k, *r| r == [2] }.to_a, h.select { |k, v, w| w.nil? && v == 1 }.to_a,
   h.select { |x| break x }, h.reject { |(k, v)| v.nil? }.to_a]
end

h = { a: 1, b: 2 }
two = ->(k, v) { v > 1 }
arrays = { [1, 2] => 3 }
seen = []
h.select { |x| seen << x }
h.reject { |x| seen << x }
[inline_loops(h), h.select { |x| x == :a }.to_a, through(h) { |x| x == :a }.to_a, h.select(&two).to_a, h.reject(&two).to_a,
 h.select { |k, v| v > 1 }.to_a, arrays.select { |a| a == [1, 2] }.to_a, seen, h.find_all { |x| x == [:a, 1] },
 h.map { |x| x }, h.any? { |x| x == [:b, 2] }]
