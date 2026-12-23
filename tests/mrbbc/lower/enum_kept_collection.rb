class StopIteration < IndexError; end
class Foo; def each; return 7 unless block_given?; yield 1; end; end
def stop(e); e.next; rescue StopIteration => x; [x.class, x.message]; end
def nm; yield; rescue NoMethodError => x; x.class; end
r = []
xs = [1, 2, 3]
e = xs.each
r << [e.next, e.next, e.peek, e.next, stop(e), stop(e)]
e.rewind
r << e.next << e.size << e.class << e.to_a << e.map { |x| x * 2 } << e.each { |x| x }
f = xs.each_with_index
r << f.next << f.next << f.size << f.to_a << f.map { |x, i| x * i } << f.select { |x, i| i > 0 }
h = {a: 1, b: 2}.each
r << h.next << h.size << h.to_a
g = (1..3).each
r << g.next << g.peek << g.size
m = xs.map
r << m.next << m.size << m.each { |x| x + 1 } << m.with_index(1) { |x, i| x * i } << m.with_index.to_a
r << xs.each.next << xs.each_with_index.next << {a: 1}.each.next << (1..3).each.next << xs.map.next << xs.each_entry.next
r << xs.each.with_object([]) { |x, a| a << x * 2 } << xs.each.with_index(1).to_a << xs.each_with_index.with_index.to_a
r << xs.each_with_index.map { |x, i| x + i } << xs.each.size << xs.each_with_index.to_a << xs.map.with_index { |x, i| x * i }
r << Foo.new.each
o = Foo.new.each
r << o
u = [xs, Foo.new].map { |v| w = v.each; w.is_a?(Integer) ? w : w.next }
r << u
r << nm { xs.next } << nm { xs.peek } << nm { xs.rewind }
q = [3, 1, 2].each
r << q.first(2) << q.include?(1) << q.count << q.sort << q.drop(1) << q.take(2) << q.select { |x| x > 1 } << q.sort_by { |x| -x }
r << q.each_slice(2).to_a << q.zip([7, 8, 9]) << q.inject(:+) << q.each_with_index.to_a << q.with_index(1).to_a
w = [3, 1].each_with_index
r << w.to_h.to_a << w.first << w.count << w.find { |x, i| i == 1 } << w.reject { |x, i| i == 0 } << w.each { |x, i| }.to_a
k = {a: 1, b: 2}.each
r << k.map { |a, b| [b, a] } << k.to_h.to_a << k.select { |a, b| b > 1 } << k.with_index.map { |(a, b), i| [a, i] }
r
