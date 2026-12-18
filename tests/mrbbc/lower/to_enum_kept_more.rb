# a kept to_enum(:scan, re) Enumerator under the Enumerable methods that run on its values (to_a first), each_with_index,
# with_index(offset), take, first(n), include?, zip, inject, sort_by, group_by, find, reject, flat_map, each_with_object, min_by,
# each_slice, Array() and a splat; size is nil, count the number of values.
s = "a1 b22 c333"
e = s.to_enum(:scan, /\d+/)
def t
  yield
rescue Exception => x
  "ERR #{x.class}: #{x.message[0, 50]}"
end
r = [t { e.each_with_index.to_a }, t { r = []; e.each_with_index { |a, i| r << [a, i] }; r }, t { r = []; e.with_index(1) { |a, i| r << [a, i] }; r },
 t { e.take(2) }, t { e.first(2) }, t { e.include?("22") }, t { e.inject { |a, b| a + b } }, t { e.reduce(0) { |a, b| a + b.to_i } },
 t { e.sort_by { |x| -x.size } }, t { e.group_by(&:size) .to_a }, t { e.find { |x| x.size == 2 } }, t { e.reject { |x| x.size == 2 } },
 t { e.flat_map { |x| [x, x] } }, t { e.each_with_object([]) { |x, a| a << x } }, t { e.min_by(&:size) }, t { e.each_slice(2).to_a },
 t { e.zip([1, 2, 3]) }, t { e.map(&:to_i) }, t { e.size }, t { e.count { |x| x.size > 1 } },
 t { e.any? { |x| x == "1" } }, t { e.all?(String) }, t { e.partition { |x| x.size > 1 } },
 t { e.tally.to_a }, t { e.max }, t { e.sum { |x| x.to_i } }, t { e.is_a?(Enumerable) }, t { Array(e) }, t { [*e] }, t { e.take_while { |x| x.size < 3 } }, t { e.filter_map { |x| x.to_i if x.size > 1 } }, t { e.first }, t { e.uniq }, t { e.map.with_index { |x, i| [x, i] } }]
r
