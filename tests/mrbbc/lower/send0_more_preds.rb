# intersect?, one? and all? without a block, Hash#to_hash, String#lines and ceil, and sleep of no time
h = {k: 1}
r = [[1, 2, 3].intersect?([3, 4]), [1, 2].intersect?([]), [1].intersect?([1.0]), ["a"].intersect?(["a"])]
r += [[nil, 1].one?, [1, 1].one?, [].one?, h.one?, [].all?, [1, nil].all?, [1, :a].all?, {}.all?]
r += [h.to_hash.equal?(h), "a\nb\n\nc".lines, "".lines, "x\n".lines, 1.5.ceil, -1.5.ceil, 3.ceil, 2.0.ceil]
r += [sleep(0), sleep(0.0)]
r
