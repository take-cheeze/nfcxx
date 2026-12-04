# sort_by with Array keys: <=> element by element (Array has no <), and the ArgumentError of keys that do not compare.
r = [[3, "b"], [1, "z"], [3, "a"], [1, "a", 0]].sort_by { |x| x }
r << [:b, :a].sort_by { |s| [s] } << [[2.5, 1], [2, 9]].sort_by { |x| x }
r << (begin; [[1, nil], [1, 2]].sort_by { |x| x }; rescue ArgumentError => e; e.message; end)
r
