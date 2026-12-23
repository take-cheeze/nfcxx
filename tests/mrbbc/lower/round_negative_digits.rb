# round, floor, ceil and truncate to negative digits (int_round_digits), half: modes, Bignums, and Float#floor and ceil with digits
r = []
[0, 1, -1, 5, 15, 25, -15, -25, 49, 50, 51, 150, 250, 9223372036854775807, -9223372036854775808, 123456789012345678901234567890].each do |i|
  [-1, -2, -7, -19, -25, 0, 3].each do |d|
    r << i.floor(d) << i.ceil(d) << i.truncate(d) << i.round(d)
    r << i.round(d, half: :even) << i.round(d, half: :down) << i.round(d, half: :up)
  end
end
[1250.0, 1350.0, -1250.5, 1249.9].each { |f| r << f.round(-2) << f.round(-2, half: :even) << f.round(-2, half: :down) << f.round(-9) << f.floor(-2) << f.ceil(-2) }
[0.29, 1.005, 123.456, -123.456, 1.0e-5, -1.0e-5, 5.015, 0.0].each { |f| (-3..5).each { |d| r << f.floor(d) << f.ceil(d) } }
b = 2**70
r << b.floor << b.ceil << b.truncate << b.round << 5.round(-30) << 5.ceil(-3)
r
