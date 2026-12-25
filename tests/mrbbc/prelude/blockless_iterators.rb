# the Enumerators of iterations without a block
class R; def map = 7; def select = 8; def each_with_index = 9; def times = 1; def each = 3; def each_char = 4; end if ARGV.size == 0
def t(l); puts "#{l} #{yield.inspect}"; rescue Exception => e; puts "#{l} #{e.class} #{e.message[0,90]}"; end
a = [1,2,3]
t(1) { a.map.with_index { |x, i| x * i } }
t(2) { a.map.with_index(1) { |x, i| x * i } }
t(3) { e = a.map; e.with_index { |x, i| x * i } }
t(4) { a.select.with_index { |x, i| i > 0 } }
t(5) { a.each_with_index.map { |x, i| x * i } }
t(6) { 3.times.map { |i| i * 2 } }
t(7) { a.each.with_index(1).map { |x, i| x * i } }
t(8) { "abc".each_char.with_index.map { |x, i| x * i } }
t(9) { a.map.each_with_index { |x, i| x * i } }
t(10) { a.each_with_index.select { |x, i| i > 0 } }
t(11) { a.each_with_index.to_h }
t(12) { a.reject.with_index { |x, i| i > 0 } }
t(13) { a.each_index.to_a }
t(14) { a.each_with_index.sort_by { |x, i| -i } }
t(15) { a.each_with_index.max_by { |x, i| -i } }
t(16) { a.group_by.with_index { |x, i| i % 2 } }
t(17) { a.sort_by.with_index { |x, i| -i } }
t(18) { a.each.with_index.to_a }
t(19) { a.flat_map.with_index { |x, i| [x, i] } }
t(20) { a.each_slice(2).map { |x| x } }
t(21) { a.each_slice(2).with_index.map { |x, i| x } }
t(22) { {a: 1}.map.with_index { |(k, v), i| [k, v, i] } }
t(23) { {a: 1}.each_with_index.map { |(k, v), i| [k, v, i] } }
