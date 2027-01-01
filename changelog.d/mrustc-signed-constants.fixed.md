- mrustc: a negative named constant in a pattern (`i32::MIN..=-1`, `LOW..=10`) matches as signed, and a constant signed
  remainder takes the dividend's sign (`7 % -2` is 1, not -1). Constant division of `-2^64_i128` is right too.
