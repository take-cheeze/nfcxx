# is_a?(Enumerable) of the builtin collections, without the program defining Enumerable (JsonApiKit's Anchoring asks
# whether an anchor's value is a collection)
values = [[1], { a: 1 }, (1..2), 'ab', 3, nil, :s, 1.5]
[values.map { |v| v.is_a?(Enumerable) }, Enumerable.to_s, [1].select { |v| v.is_a?(Enumerable) }]
