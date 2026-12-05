# dig, except, slice and values_at of a splat of arguments
h = {a: {b: [1, 2]}, c: 3, d: 4}
path = [:a, :b, 1]
keys = [:c, :zz]
r = [h.dig(*path), h.except(*keys), h.slice(*keys), h.values_at(*keys), [5, 6, 7].values_at(*[2, 0]), "hello".slice(*[1, 2])]
r += [h.slice(*[]), h.except(*[])]
r
