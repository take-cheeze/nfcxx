# Array: assoc, fetch with a block, []= of a Range, repeated and plain combinations, push of nothing.
r = []
r << begin
  [[1,2],[3,4]].assoc(3).to_a + [[1,2],[3,4]].rassoc(2) + [[1], 5, [nil, 2]].rassoc(2)
end
r << begin
  [[1,2,3].fetch(1) { 9 }, [1,2,3].fetch(-3) { 9 }, [1,2,3].fetch(-4) { |i| i }, [1,2,3].fetch(3) { |i| i }]
end
r << begin
  a = [1,2,3]; a[1..1] = [7,8]; a[0...2] = 9; a[5..6] = 1; a[-1..] = [4,5]; a
end
r << begin
  a = [1,2,3]; a[2..0] = [0]; a[..0] = []; a
end
r << begin
  a = [1]; begin; a[-3..1] = 2; rescue RangeError => e; e.message; end
end
r << begin
  [[1,2].repeated_permutation(2).to_a, [1,2,3].repeated_combination(2).to_a, [1,2].repeated_combination(3).to_a, [1,2].repeated_permutation(0).to_a, [1].repeated_permutation(3).to_a, [].repeated_combination(1).to_a, [1,2].repeated_permutation(-1).to_a]
end
r << begin
  [[1,2,3,4].combination(2).to_a, [1,2,3].combination(3).to_a, [1,2,3].combination(0).to_a, [1,2].combination(3).to_a, [1,2,3].permutation(2).to_a]
end
r << begin
  r = []; [1,2].repeated_combination(2) { |a, b| r << a + b }; [3,4,5].combination(2) { |a, b| r << a * b }; r
end
r << begin
  [Float::MAX > 1e308, Float::MIN < 1e-300, Float::DIG, [1, 2].any?(2) { false }, [1].push, [2].append]
end
r << begin
  [1].freeze.push rescue $!.class
end
r
