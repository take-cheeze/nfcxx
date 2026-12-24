# Enumerable's methods on a Hash: the block gets each [key, value] pair (to_h's gets the key and the value as two).
def of(h)
  o = []
  o << h.count << h.count([:a, 1]) << h.count { |x| x == [:a, 1] } << h.count { |k, v| v > 1 } << h.count(&:first)
  o << h.none? { |k, v| v > 5 } << h.first << h.first(1) << h.take(1) << h.drop(1)
  o << h.sort { |x, y| y <=> x } << h.sort_by { |k, v| v } << h.sort_by(&:last) << h.min << h.max << h.minmax
  o << h.max { |x, y| x[1] <=> y[1] } << h.uniq << h.uniq { |k, v| 1 } << h.tally.to_a
  o << h.zip([5, 6]) << h.zip([5]) { |x| o << x } << h.group_by { |k, v| v.odd? }.to_a
  o << h.take_while { |k, v| v > 1 } << h.filter_map { |k, v| k if v > 1 } << h.flat_map { |k, v| [k] * v }
  o << h.to_h { |k, v| [v, k] }.to_a << h.to_h { |x| [x, 1] }.to_a << h.transform_values(&:to_s).to_a
  o << h.each_slice(1).to_a << h.each_cons(2).to_a << h.each_slice(2) { |x| o << x }.equal?(h)
  o << h.each_cons(1) { |x| o << x }.equal?(h)
  o
end

def leave(h) = h.each_slice(1) { |x| return x }

h = { b: 2, a: 1 }
bad = begin
  h.to_h { |k, v| k }
rescue TypeError => e
  e.class
end
[of(h), of({}), leave(h), h.each_slice(1) { |x| break :out }, h.count { |x| break x }, h.to_h { |k, v| break k }, bad]
