# Symbol blocks of more builtins: sort_by(&:first), index(&:sym) and map of zero-argument builtins.
r = []
r << [[3, "c"], [1, "a"], [2, "b"]].sort_by(&:first)
r << [1, -2, 3].map(&:abs) << [1, 2, 3].map(&:even?) << [0, 1].map(&:zero?) << [255, 1].map(&:bit_length)
r << ["a b", " c"].map(&:split) << [[2, 1], [3]].map(&:sort) << ["ab", "c"].map(&:chars) << [1.5, -2.7].map(&:truncate)
r << [nil, 0, false].index(&:nil?) << [1, 2.5, :x].map(&:class) << ["1", "22"].map(&:to_i) << [1, 2].map(&:to_f)
r << [[1, [2]], [3]].map(&:flatten) << [String, Integer].map(&:name) << [3, 4].map(&:-@)
r
