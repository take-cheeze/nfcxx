# array and hash iteration with blocks
a = (1..2_000).to_a
h = {}
total = 0
30.times do |k|
  a.each { |x| total += x * k }
  b = a.map { |x| x + k }.select { |x| x.even? }
  total += b.size
  a.each_with_index { |x, i| h[i % 97] = x if x % 3 == k % 3 }
  h.each { |key, v| total += key ^ v }
end
puts total
