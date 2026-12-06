# reverse_each without a block: the elements from the last (a Hash's pairs) as an Array, which the chained call takes
a = [1, 2, 3, 4]
r = []
r << a.reverse_each.to_a
r << a.reverse_each.map { |x| x * 10 }
r << a.reverse_each.detect { |x| x < 3 }
r << a.reverse_each.first
r << { a: 1, b: 2 }.reverse_each.to_a
r << [].reverse_each.to_a
r << a
r
