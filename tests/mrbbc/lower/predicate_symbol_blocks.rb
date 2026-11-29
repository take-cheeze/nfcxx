[[nil, false, 1].map(&:nil?), [[], [1], "", {}].map(&:empty?), ["a", "b"].map(&:to_sym), [:a, :b].map(&:intern)]
