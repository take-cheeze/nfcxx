seen = [1, 2, 3].each_with_object([]) { |x, memo| memo << x }
[[1, 2, 3].each_with_object(nil) { |x, memo| memo }, seen]
