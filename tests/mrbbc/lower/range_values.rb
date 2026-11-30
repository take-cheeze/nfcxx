def range_with_large_bounds
  (-9223372036854775808..9223372036854775807)
end
first = -9223372036854775808
last = 9223372036854775807
range = range_with_large_bounds
"allocate".dup
other = (first..last)
lookup = { (1..3) => "included", (1...3) => "excluded" }
source = "abc".freeze
copy = source[0..-1]
copy.setbyte(0, 120)
item = "shared"
array = [item].freeze
array_copy = array[0..-1]
item.setbyte(0, 83)
result = [[range, other].map(&:begin), [(1..3), (1...3)].map(&:end), [(1..3), (1...3)].map(&:exclude_end?), source, copy, copy.equal?(source), copy.frozen?, array_copy.equal?(array), array_copy.frozen?, array_copy[0].equal?(item), array_copy[0],"abcd"[0..last], "abcd"[0...last], [0, 1, 2, 3][0..last], [0, 1, 2, 3][0...last], "abcd"[(first + 1)..last], "abcd"[(nil..last)], "abcd"[0..(first + 1)], [].__send__(:[], (last..nil)), range.begin, range.end, range.exclude_end?, range == other, range == (first...last), range.is_a?(Range), range.class.to_s, range.frozen?, range.freeze.equal?(range), range.frozen?, (nil..nil).inspect, (1..nil).inspect, (nil...2).inspect, (-2..3).inspect, (1..3) === 3, (1...3) === 3, (nil..nil) === 5, lookup[(1..3)], lookup[(1...3)], lookup[(2..3)]]
result
