# Integer#times without a block: an Enumerator, lowered as the Array 0...n where the next call consumes it
seen = []
ok = 5.times.all? do |k|
  seen << k
  k < 2
end
w = 3
fns = []
tbl = w.times.all? do |k|
  if k.even?
    fns << k * 10
    true
  else
    fns << k
    k < 5
  end
end
[4.times.map { |i| i * i }, 5.times.select { |i| i.odd? }, 5.times.reject(&:even?), 3.times.to_a, 0.times.to_a, -2.times.map { |i| i }, 4.times.all? { |i| i < 4 }, 4.times.any? { |i| i > 2 }, 3.times.none? { |i| i > 5 }, 6.times.inject(0) { |s, i| s + i }, ok, seen, tbl, fns, 5.times.sum, 3.times.each_with_object([]) { |i, m| m.unshift(i) }, 4.times.find { |i| i > 1 }, 7.times.count, 4.times.flat_map { |i| [i, -i] }, 3.times.map(&:to_s)]
