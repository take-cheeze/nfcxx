# Builtins of pathb-ssa-qbe.rb: each_index without a block, bit_length, split with no argument, Range#cover?, each_slice,
# round(half:), String#delete and print.
r = []
r << [10, 20, 30].each_index.map { |i| i * 2 }
seen = []
[:a, :b, :c].each_index { |i| seen << i unless i == 1 }
r << seen
r << [0, 1, 255, 256, -1, -256, -257, 2**62].map { |v| v.bit_length }
r << "  a b\t c\n".split << "".split << "   ".split
r << (-2**31...2**31).cover?(2**31) << (-2**31...2**31).cover?(-2**31) << (1..3).cover?(3)
groups = []
[1, 2, 3, 4, 5].each_slice(2) { |g| groups << g }
r << groups
r << [0.5, 1.5, 2.5, -0.5, -1.5, 3.7].map { |x| x.round(half: :even) }
r << [0.5, 1.5, 2.5, -2.5].map { |x| x.round(half: :down) } << [2.5, -2.5].map { |x| x.round(half: :up) }
r << 2.25.round(1, half: :even) << 2.35.round(1, half: :even) << 7.round(half: :even)
r << (begin; 1.5.round(half: :odd); rescue ArgumentError => e; e.message; end)
r << "\"a-b+c.d\"".delete('"') << "-1.5e+3".delete("-+.") << "hello world".delete("l-o") << "abc".delete("^b")
print "x", 1, :y, nil, 2.5, "\n"
r
