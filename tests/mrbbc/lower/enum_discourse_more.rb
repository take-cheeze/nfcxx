def test_drop_while_return
  [1, 2, 3, 4].drop_while { |x| return [:early, x] if x == 2; x < 3 }
end

def test_slice_when_return
  [1, 2, 4, 5].slice_when { |a, b| return [:sw_ret, a, b] if b - a > 1; false }
end

def test_chunk_return
  [1, 2, 3].chunk { |x| return [:ch_ret, x] if x == 2; true }
end

out = []

# drop_while
out << [1, 2, 3, 1, 2].drop_while { |x| x < 3 }
out << [].drop_while { |x| true }
out << [1, 2, 3].drop_while { |x| true }
out << [1, 2, 3].drop_while { |x| false }
out << (1..5).drop_while { |x| x < 4 }
out << { a: 1, b: 2, c: 3 }.drop_while { |k, v| v < 2 }
out << Set[10, 20, 30].drop_while { |x| x < 25 }
out << [2, 4, 5, 6].drop_while(&:even?)
out << [1, 2, 3].drop_while { |x| break :dw_break if x == 2; true }
out << test_drop_while_return
out << (1..).lazy.drop_while { |x| x < 4 }.map { |x| x * 10 }.first(3)
out << [1, 2, 3].lazy.drop_while { |x| x < 10 }.to_a

# each_cons without a block
out << [1, 2, 3, 4].each_cons(2)
out << [1, 2, 3].each_cons(3)
out << [1, 2].each_cons(3)
out << [1, 2, 3].each_cons(1)
out << [].each_cons(2)

# slice_when
out << [].slice_when { |a, b| a != b }
out << [42].slice_when { |a, b| raise "must not run" }
out << [1, 2, 4, 5, 7].slice_when { |a, b| b - a > 1 }
out << [1, 2, 3].slice_when { |a, b| false }
out << [1, 2, 3].slice_when { |a, b| true }
out << { a: 1, b: 1, c: 2 }.slice_when { |p1, p2| p1[1] != p2[1] }
out << Set[1, 2, 5, 6].slice_when { |a, b| b - a > 1 }
out << test_slice_when_return

# chunk
out << [].chunk { |x| x }
out << [1, 1.0, 2, 3, 3].chunk { |x| x }
out << [1, 2, nil, 3, 4, 5].chunk { |x| x&.odd? }
out << [1, 2, 3, 4].chunk { |x| x == 2 ? :_separator : x == 3 ? :_alone : true }
out << { a: 1, b: 1, c: 2 }.chunk { |k, v| v }
out << Set[1, 3, 2, 4].chunk(&:odd?)
out << test_chunk_return

# Kernel#warn (redirect $stderr to $stdout to capture output)
old_err = $stderr
$stderr = $stdout
out << warn()
out << warn("w1", "w2\n", [3, nil])
$stderr = old_err

out
