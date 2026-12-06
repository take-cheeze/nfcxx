# Set's Enumerable methods (the elements in insertion order) and its mutating block methods
s = Set[3, 1, 2]
r = []
seen = []
r << s.each { |x| seen << x } << seen
r << s.map { |x| x * 2 } << s.select { |x| x > 1 } << s.filter { |x| x < 3 } << s.reject { |x| x.odd? } << s.find { |x| x < 3 }
r << s.detect(&:even?) << s.any? { |x| x > 2 } << s.all? { |x| x > 0 } << s.none? { |x| x > 5 } << s.count { |x| x.odd? }
r << s.sort << s.sort_by { |x| -x } << s.min << s.max << s.minmax << s.sum << s.first << s.first(2) << s.to_a
r << s.group_by(&:odd?) << s.partition(&:odd?) << s.each_slice(2).to_a << s.inject(:+) << s.reduce(10) { |a, x| a + x }
r << s.each_with_object([]) { |x, a| a.unshift(x) } << s.flat_map { |x| [x, x] } << s.filter_map { |x| x * 3 if x > 1 }
r << s.max_by { |x| x % 3 } << s.min_by { |x| -x } << s.sort { |a, b| b <=> a } << s.count << s.count(2) << s.tally
r << s.include?(2) << s.join("-") << s.to_h { |x| [x, x * x] } << s.any? << s.take(2) << s.each_with_index.to_a
idx = []
r << s.each_with_index { |x, i| idx << [x, i] } << idx << s.length << s.uniq << s.take_while { |x| x > 2 }
r << s.reverse_each.to_a << s.grep(2..3) << s.zip([:a, :b, :c]) << s.one? << s.all?
t = Set[1, 2, 3, 4]
r << t.select! { |x| x < 4 } << t.select! { |x| x < 4 } << t.reject! { |x| x == 1 } << t.reject! { |x| x == 9 } << t
u = Set[1, 2, 3]
r << u.delete_if { |x| x.odd? } << u.keep_if { |x| x > 5 } << u << u.empty?
v = Set[1, 2]
r << v.map! { |x| x * 10 } << v << v.filter! { |x| x > 10 } << v
w = Set[1, 2, 3]
r << w.each { |x| break x * 100 if x == 2 }
r
