# Enumerator::Lazy (CRuby's run: the pinned mruby's lazy is a gem it does not build): map, select, filter, reject,
# filter_map, take_while, take, each_slice, first, first(n), to_a, force, each and find over an Array, a Hash and
# Ranges (an endless one too); a block runs only for the elements that reach it
seen = []
r = []
l = [1, 2, 3, 4, 5, 6].lazy
r << l.class << l.map { |x| seen << x; x * 2 }.select { |x| x > 4 }.first(2) << seen
r << l.reject { |x| x.even? }.to_a << l.filter_map { |x| x * 10 if x.odd? }.force << l.take(2).to_a << l.take(0).to_a
r << l.take_while { |x| x < 4 }.map { |x| -x }.to_a << l.each_slice(4).to_a << l.each_slice(4).first
r << l.select { |x| x.even? }.first << l.map { |x| x }.first(0) << [].lazy.first << [].lazy.map { |x| x }.to_a
seen = []
r << (1..).lazy.map { |x| seen << x; x * x }.select { |x| x.odd? }.first(3) << seen
r << (1..10**6).lazy.take(3).to_a
r << (1..20).lazy.each_slice(3).map { |s| s.sum }.take(4).to_a << (1...10).lazy.filter { |x| x % 3 == 0 }.to_a
r << { a: 1, b: 2, c: 3 }.lazy.map { |k, v| "#{k}#{v}" }.to_a << l.find { |x| x > 3 }
out = []
l.take(3).each { |x| out << x }
r << out
r << l.map { |x| x + 1 }.take(3).each_slice(2).to_a
words = %w[Apple banana cherry Avocado apricot]
r << words.lazy.select { |w| w.downcase.include?("a") }.first(3)
r << [3, 1, 2].lazy.take(5).to_a << l.lazy.to_a.size
r
