# Enumerable's methods on a Range, and max and min of Arrays
r = (1..4)
o = []
o << r.none? { |x| x > 5 } << r.partition(&:odd?) << r.sort_by { |x| -x } << r.sort { |a, b| b <=> a }
o << r.uniq { |x| x % 2 } << r.uniq << r.zip(5..8) << r.min_by { |x| -x } << r.max_by { |x| -x } << r.count(2)
o << r.tally.to_a << r.each_slice(3).to_a << r.each_cons(3).to_a << r.each_slice(2) { |x| o << x }
o << r.take(2) << (1..).take(2) << r.drop(3) << r.max { |a, b| b <=> a }
o << [[1, 2], [0, 3], [1, 1]].max << [[1, 2], [0, 3]].min << [5, 6].each_with_index.max
o << begin
  [[1], [:a]].max
rescue ArgumentError => e
  e.message
end
o
