# a blockless each_char and each_byte are Enumerators (the lowering used to refuse them)
[ "ab".each_char.to_a, "ab".each_byte.to_a, "ab".each_char.map { |c| c.upcase }, "ab".each_byte.map { |b| b + 1 } ]
