acc = []
r = [1, 2, 3].reverse_each { |x| acc << x }
acc2 = []
[1, 2].reverse_each { |x| acc2 << x * 10 }
[acc, acc2, r.class, [].reverse_each { |x| acc << x }.size]
