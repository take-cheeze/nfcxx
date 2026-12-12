# Array#rindex of a value and with a block: the last matching index, nil when none, the block's break value
xs = [1, 2, 3, 2, 1]
r = []
r << xs.rindex(2) << xs.rindex(9) << xs.rindex(1) << xs.rindex { |x| x == 2 } << xs.rindex { |x| x > 5 }
r << xs.rindex { |x| break :stopped if x == 2; false }
r << [].rindex(1) << ["a", "b", "a"].rindex("a") << [[1], [2], [1]].rindex([1])
r << "banana".rindex("an") << "banana".rindex("an", 2)
r
