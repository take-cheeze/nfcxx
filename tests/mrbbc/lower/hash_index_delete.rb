# A Hash's index keeps a code for each key: a delete places the remaining keys again from the codes, and a larger index
# is filled from them. Lookups after deletes, inserts and growth find what CRuby finds, for String, Symbol, small and
# large Integer, Array and Struct keys, and past 65535 keys (the index's wide slots).
P = Struct.new(:a, :b)
h = {}
300.times { |i| h["k#{i}"] = i }
sum = 0
300.times do |i|
  sum += h.delete("k#{i}") if i % 3 == 0
  sum += h["k#{i + 1}"].to_i
  h["n#{i}"] = -i if i % 7 == 0
end
mixed = {}
100.times do |i|
  mixed[i] = :int
  mixed["#{i}"] = :str
  mixed[:"s#{i}"] = :sym
  mixed[[i, "x"]] = :ary
  mixed[P.new(i, "p")] = :struct
  mixed[(1 << 70) + i] = :big
end
100.times do |i|
  next unless i.odd?
  mixed.delete(i)
  mixed.delete("#{i}")
  mixed.delete([i, "x"])
  mixed.delete(P.new(i, "p"))
  mixed.delete((1 << 70) + i)
end
found = 0
100.times do |i|
  found += 1 if mixed.key?(i)
  found += 10 if mixed.key?("#{i}")
  found += 100 if mixed.key?(:"s#{i}")
  found += 1000 if mixed.key?([i, "x"])
  found += 10_000 if mixed.key?(P.new(i, "p"))
  found += 100_000 if mixed.key?((1 << 70) + i)
end
big = {}
70_000.times { |i| big[i] = i * 2 }
big_sum = 0
70_000.times { |i| big_sum += big[i] if i % 1000 == 0 }
(0...70_000).step(500) { |i| big.delete(i) }
small = { "a" => 1, b: 2, 3 => 3 }
small.delete("a")
small["c"] = 4
[sum, h.size, h["k1"], h["k3"], h["n7"], h.keys.first(3), h.keys.last(2), found, mixed.size, mixed[1], mixed[2], mixed["2"],
 big_sum, big.size, big[500], big[501], big[69_999], big.delete(123_456), small.keys, small["a"], small[:b], small[3], small["c"],
 { 1 => :a }[1.0], { "x" => 1 }[:x], { [1] => 2 }[[1]], { [1] => 2 }[[1.0]]]
