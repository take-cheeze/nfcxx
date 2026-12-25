# the iterations whose Enumerator the runtime makes, without a block, and max and min of n (refused before)
out = [[1, nil].filter_map.to_a, [1].filter.to_a, [1, 2].flat_map { |x| [x, x] }, [1].flat_map.to_a, [1, 2].reject.with_index { |_, i| i == 0 },
 [1].max(1), [3, 9, 4].max(2), [3, 9, 4].min(2), [3, 9].select.with_index { |_, i| i == 1 }]
out
