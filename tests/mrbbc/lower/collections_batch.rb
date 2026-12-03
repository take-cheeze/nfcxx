# Array#shift, Array#first(n), Array#sort (numbers and strings), Array#take_while and each_index with a block, Array#tally,
# Hash#keys, Hash#values, Hash#each_key and each_value, and Integer#upto and downto with a block.
acc = []
a = [1, 2, 3]
x = a.shift
acc << x << a << a.first(1) << [].first(0) << [2.5, 1, 0].sort << ["b", "a", "ab"].sort
acc << [["a", "b", "a"].tally] << [3, 1, 2].take_while { |v| v > 0 }
[7, 8].each_index { |i| acc << i }
h = { "a" => 1, "b" => 2 }
h.each_key { |k| acc << k }
h.each_value { |v| acc << v }
acc << h.keys << h.values
5.downto(3) { |i| acc << i }
1.upto(2) { |i| acc << i }
acc
