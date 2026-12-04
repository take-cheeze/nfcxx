# Array#-, Array#& and Array#|: eql? comparison, order of first appearance, duplicates. (An Integer against an equal Float is
# left out: CRuby keeps 1.0 in [1.0] - [1], as the runtime does, and the pinned mruby removes it.)
a = [1, 2, 2, 3, "x", :s, [4], 1.5, nil]
b = [2, "x", [4], 1, false]
r = []
r << (a - b)
r << (a & b)
r << (a | b)
r << ([1, 1, 2] & [1])
r << ([1, 1, 2] | [2, 3, 3])
r << ([] - [1])
r << ([nil, false] - [nil])
r << ([3, 3] - [])
r << (b | [])
r
