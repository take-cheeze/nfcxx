# A core iterator without a block whose value is kept: the Enumerator of the call, with its name, arguments and size
def show(n)
  value = yield
  puts "#{n}: #{value.inspect}"
rescue StandardError => e
  puts "#{n}: #{e.class}: #{e.message}"
end

a = [3, 1, 2]
show(1) { a.minmax { |x, y| y <=> x } }
show(2) { [a.combination(2), a.combination(2).to_a, a.combination(2).map(&:sum), a.combination(2).with_index.to_a] }
show(3) { [a.permutation, a.permutation.first(2), a.permutation(2).to_a.size, a.repeated_combination(2).to_a, a.repeated_permutation(2).count] }
show(4) { [a.rindex, a.rindex(1), a.rindex { |x| x < 3 }, a.rindex.with_index { |x, i| x == 1 }] }
show(5) { [a.tally({a: 5}), a.to_set.tally({3 => 1}), (1..2).tally({1 => 4})] }
show(6) { [a.product, a.product([1]), a.product([1], [2]) { |x| x }] }
show(7) { [a.each_slice(2), a.each_slice(2).to_a, a.each_slice(2).map(&:sum), a.each_cons(2).to_a, a.each_slice(2).with_index.map { |x, i| [i, x] }, a.each_slice(2).size] }
show(8) { [a.each.next, a.each.with_index(1).to_a, a.each_with_index.map { |x, i| x * i }, a.each.inspect, a.reverse_each.first, a.reverse_each.to_a] }
show(9) { e = a.each; [e.next, e.next, e.next, (e.next rescue $!.class)] }
S = Struct.new(:x, :y)
s = S.new(1, 2)
show(10) { [s.each, s.map, s.map.with_index { |v, i| v * i }, s.select, s.select.with_index { |v, i| i == 1 }, s.each_pair, s.each_pair.to_a, s.dig(2), s.dig(:x)] }
show(11) { [s.inject(:+), s.reduce(5) { |m, v| m + v }, s.values_at(0, 1), s.each_with_index.to_a, s.sort_by.with_index { |v, i| -i }] }
set = Set[3, 1, 2]
show(12) { [set.each, set.map, set.map.with_index { |v, i| v * i }, set.select, set.select.with_index { |v, i| i > 0 }, set.group_by, set.each_slice(2), set.each_slice(2).to_a] }
show(13) { [{a: 1}.each, {a: 1}.map, {a: 1}.each_with_index.to_a, {a: 1}.map.with_index { |(k, v), i| [k, v, i] }, {a: 1, b: 2}.min_by, {a: 1}.each_slice(1).to_a] }
show(14) { [a.find, a.find.with_index { |v, i| i == 1 }, a.each_entry, a.chunk, a.take_while, a.take_while.with_index { |v, i| i < 2 }, a.minmax_by, a.minmax_by.with_index { |v, i| i }] }
show(15) { [3.times, 3.times.map { |x| x }, 1.upto(3), 3.downto(1).to_a, "ab".each_char, "ab".each_char.to_a, "ab".each_char.with_index.map { |c, i| c * i }, "a\nb".each_line.to_a] }
show(16) { [a.cycle, a.cycle.first(5), a.cycle(2).to_a, a.each_with_object([]), a.each_with_object([]).to_a] }
show(17) { b = a.dup; [b.map!, b.map!.with_index { |x, i| x * i }, b, b.collect!, b.sort_by!.with_index { |x, i| -i }] }
show(18) { x = a.each_slice(2); [x.next, x.peek, x.size, x.rewind.class, x.next] }
show(19) { [a.each.with_object(:o).to_a, a.each_index, a.each_index.to_a, a.each_index.select { |i| a[i] > 1 }] }
show(20) { [(1..4).each_slice(2), (1..4).each_slice(2).to_a, (1..4).each_cons(2).map { |x, y| y - x }, (1..3).each_with_index.to_a, (1..3).map, (1..3).select.with_index { |x, i| i > 0 }] }
class T; include Enumerable; def each; return to_enum(:each) unless block_given?; yield 5; yield 6; self; end; end
show(21) { x = T.new; [x.each_slice(1).to_a, x.map.with_index { |v, i| [v, i] }, x.each_with_index.to_a, x.lazy.map { |v| v + 1 }.first(1), x.each_entry.to_a, x.each.next] }
def ret(x) = x.each_slice(2)
show(22) { [ret(a), ret(1..3), ret(a).to_a] }
show(23) { [a.each.each.equal?(nil), a.each + [4], (a.each + [4]).to_a, a.each.chain([1]).to_a, a.each.lazy.map { |x| x }.to_a] }
show(24) { a.each_slice(0) }
show(25) { [a.grep(1..2), a.grep(->(x) { x > 1 }), ["b", nil].grep(Comparable), a.grep_v(->(x) { x > 1 })] }
class Boom; def each_slice(n) = "mine #{n}"; end
show(26) { x = Boom.new.each_slice(2); x }
class MyA < Array; def each_slice(n) = "own"; end
show(27) { x = MyA.new([1]).each_slice(2); x }
