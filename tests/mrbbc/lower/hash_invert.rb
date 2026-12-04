# Hash#invert: each value to its key; a repeated value keeps the later key, at the first one's place; and Hash#sort (the sort of the pairs, Arrays by <=>) of it, as optcarrot's build_loop does
r = []
r << { a: 1, b: 2 }.invert
r << { "x" => :y, "z" => :y, "w" => :v }.invert
r << {}.invert
h = { 1 => [1, 2], 3 => [4] }
r << h.invert
r << h.invert.invert
r << { a: 1, b: 2 }.invert.sort
r << { "x" => [2, 1], "y" => [1, 5], "z" => [1, 2, 0] }.invert.sort
r << { 3 => :c, 1 => :a, 2 => :b }.sort
r
