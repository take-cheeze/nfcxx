# partition, sort_by!, max_by and min_by with a block (an Array's elements, a Hash's pairs), and Hash#each_pair
a = [3, 1, 4, 1, 5, 9, 2, 6]
h = {a: 3, b: 1, c: 2}
seen = []
r = [a.partition { |x| x.even? }, a.partition(&:odd?), h.partition { |k, v| v > 1 }, [].partition { |x| x }]
b = a.dup
r += [b.sort_by! { |x| -x }, b, a.max_by { |x| x % 4 }, a.min_by { |x| x % 4 }, [].max_by { |x| x }, h.max_by { |k, v| v }]
r += [h.min_by { |k, v| v }, %w[bb a ccc].min_by(&:size), [2, 2.0, 1].max_by { |x| x }]
r += [h.each_pair { |k, v| seen << "#{k}=#{v}" }, seen]
r
