# Array#group_by (keys in order of first appearance, elements in order) and Hash#transform_values (a new Hash).
g = [1, 2, 3, 4, 5].group_by { |x| x > 2 ? "big" : "small" }
[g["big"], g["small"], g.length, g.transform_values { |xs| xs.map { |x| x * 10 } }, { "a" => 1, "b" => 2 }.transform_values { |v| v + 100 }]
