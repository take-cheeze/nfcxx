# A pattern and a block: the pattern is used, as CRuby does (with a warning).
[[1, 2].any?(1) { |x| x > 5 }, [1, 2].any?(3) { |x| x > 0 }, {a: 1}.any?([:a, 1]) { false }]
