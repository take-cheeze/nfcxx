[1.then { |x| x + 1 }, "a".yield_self { |x| x + "b" }, [1, 2].then { |x| x.size }]
