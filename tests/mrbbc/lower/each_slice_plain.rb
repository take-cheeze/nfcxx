# Array#each_slice(n) without a block: the slices (the Enumerator's to_a), as optcarrot's mappers split their banks
a = [1, 2, 3, 4, 5, 6, 7]
[a.each_slice(3).to_a, a.each_slice(7).to_a, [].each_slice(2).to_a, a.each_slice(2).map { |s| s.size }]
