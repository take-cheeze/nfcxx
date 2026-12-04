# Array#fill of a value, a start, a start and a length, a Range, and the block forms (a growing span pads with nil)
r = []
r << [1, 2, 3].fill(0)
r << [1, 2, 3, 4].fill(:x, 2)
r << [1, 2, 3, 4].fill(:x, -3)
r << [1, 2, 3, 4].fill(:x, -9)
r << [1, 2, 3, 4].fill(:x, 1, 2)
r << [1, 2].fill(:x, 1, 4)
r << [1, 2].fill(:x, 4, 1)
r << [1, 2, 3].fill(:x, 1, -1)
r << [1, 2, 3].fill(:x, nil)
r << [1, 2, 3].fill(:x, nil, 2)
r << [1, 2, 3, 4, 5].fill(:x, 1..2)
r << [1, 2, 3, 4, 5].fill(:x, 1...-1)
r << [1, 2, 3].fill(:x, 2..5)
r << [1, 2, 3].fill(:x, -2..)
r << [1, 2, 3].fill { |i| i * i }
r << [1, 2, 3, 4].fill(2) { |i| -i }
r << [1, 2, 3, 4].fill(1, 2) { |i| i.to_s }
r << [1, 2, 3, 4].fill(1..2) { |i| i + 10 }
a = Array.new(3)
b = a.fill(7)
r << a << b.equal?(a)
r
