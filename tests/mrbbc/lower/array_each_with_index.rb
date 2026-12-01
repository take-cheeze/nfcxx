pairs = []
r = %w[a b c].each_with_index { |s, i| pairs << [s, i] }
sum = 0
[4, 5].each_with_index { |x, i| sum += x * i }
[pairs, sum, r.size, [].each_with_index { |x, i| sum += 1 }]
