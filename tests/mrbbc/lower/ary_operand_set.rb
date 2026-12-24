# ARY_OPERAND of a Set: include? and member? of a literal pair look the items up without the array.
s = Set.new([[1, 2], ["a", :b], 3])
def inc(s, a, b) = [s.include?([a, b]), s.member?([a, b])]
r = [inc(s, 1, 2), inc(s, "a", :b), inc(s, 2, 1), inc(s, 1.0, 2)]
40.times { |i| s << [i, -i] }
r << inc(s, 33, -33) << inc(s, 33, 33) << s.size
r << (s == [1, 2]) << (s != [1, 2])
r
