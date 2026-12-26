# What programs do with the Enumerators of core methods, and the small core methods beside them
def show(n)
  value = yield
  puts "#{n}: #{value.inspect}"
rescue StandardError => e
  puts "#{n}: #{e.class}: #{e.message}"
end

a = [3, 1, 2]
show(1) { [a.values_at(0..1), a.values_at(1..5), a.values_at(3..5), a.values_at(4..5), a.values_at(-2..), a.values_at(0, 1...3, 9), a.values_at(..1), a.values_at(2..0)] }
show(2) { a.values_at(-5..1) }
show(3) { [Set[1].disjoint?({a: 5}), Set[1].intersect?([1]), Set[1].disjoint?(1..3)] }
show(4) { Set[1].disjoint?(3) }
show(5) { [a.to_enum, a.to_enum.to_a, (1..2).lazy.to_enum.to_a, a.each.max_by(2) { |x| x }, a.each.min_by(1), a.each.min_by { |x| x }, a.each.max_by.with_index { |x, i| i }] }
show(6) { [a.each + [4]] }
show(7) { [a.each_with_index.tally({x: 1})] }
show(8) { h = {a: 1}; [h.sum { |k, v| v }, h.each_with_index.map { |(k, v), i| [k, v, i] }, h.min_by { |k, v| v }, h.each_slice(2).map { |x| x }, h.lazy.map { |k, v| v }.to_a] }
show(9) { r = []; a.each_slice(2) { |x, y| r << [y, x] }; a.each_cons(2).each_with_index { |(x, y), i| r << [x, y, i] }; r }
show(10) { a.each_with_index.select { |x, i| i > 0 }.map(&:first) }
show(11) { a.each_with_index.sort_by { |x, i| -i }.first }
show(12) { a.each_with_index.to_h { |x, i| [i, x] } }
show(13) { a.each_with_index.max }
show(14) { a.each_with_index.group_by { |x, i| i.even? } }
show(15) { a.each_with_index.reduce(0) { |m, (x, i)| m + x * i } }
show(16) { e = a.each_with_index; [e.to_a, e.map { |x, i| x }, e.find { |x, i| i == 2 }, e.count, e.include?([1, 1]), e.first, e.reject { |x, i| i == 0 }] }
show(17) { e = a.each_slice(2); [e.map { |x, y| [y, x] }, e.include?([2]), e.to_a.flatten, e.with_index.to_a, e.each_with_index.map { |(x, y), i| [x, y, i] }, e.reverse_each.to_a, e.zip([1]), e.each_with_object([]) { |v, m| m << v }] }
show(18) { a.each_slice(2).to_h { |x, y| [x, y] } }
show(19) { a.each_slice(2).inject(:+) }
show(20) { a.each_entry.sort }
def g = [1, 2].each { |x| return to_enum(:g) if x == 2 }
show(21) { g.class }
show(22) { x = a.reverse_each; [x.with_index.to_a, x.next, x.map { |v| v }] }
show(23) { [a.sort_by.with_index { |x, i| -i }, a.group_by.with_index { |x, i| i % 2 }, a.partition.with_index { |x, i| i > 0 }, a.flat_map.with_index { |x, i| [x] * i }] }
show(101) { (1..).each.next }
show(102) { (1..).each_slice(2).first(2) }
show(103) { (1..).each_with_index.first(2) }
show(104) { (1..).each.with_index(1).first(2) }
show(105) { e = (1..).each; [e.next, e.next, e.peek] }
show(106) { (1..).each_cons(2).first(2) }
show(107) { (1..).map.with_index { |x, i| break [x, i] if i > 2 } }
show(108) { (1..).each_entry.first(2) }
show(109) { (1..).each.lazy.map { |x| x * 2 }.first(2) }
show(1010) { (1..).each_slice(2).each { |x| break x } }
show(1013) { (1..).each.size }
show(1014) { [1, 2].cycle.lazy.map { |x| x + 1 }.first(3) }
show(1015) { [("a".."c").each.size, (1..3).map.size, (1.0..3).respond_to?(:size), (1...5).each_slice(3).size, (1..0).each.size, (1..).each_slice(2).size, (1..).each_with_index.size] }
# more elements than a gathered Range may hold on a small target (a collection at every allocation gets few: it would take hours)
MANY = ENV["MRBBC_GC_THRESHOLD"] ? 10 : 1_000_000
show(1016) { [(1..3 * MANY).each_slice(MANY).map { |x| x.size == MANY }, (1..2 * MANY).each_with_index.find { |x, i| x == 5 }] }
