# sum: a start value, a Range, and the compensated sum of Floats, with a block and without.
r = []
r << begin
  [(1..10).sum, (1...10).sum, (5..1).sum, (1..10**9).sum, ("a".."c").sum(""), (1..4).sum(10), (1..4).sum { |x| x * 2 }, (1..4).sum(0.5) { |x| x * 2 }]
end
r << begin
  [[0.1,0.2,0.3].sum, [0.1,0.2,0.3].sum(0.0), [0.1,0.2,0.3].sum { |x| x }, [3, 0.1, 0.2, 0.3].sum, [1e100, 1.0, -1e100].sum, [1, 2, 3.5].sum, [Float::INFINITY, 1.0].sum, [1.0, Float::INFINITY, -Float::INFINITY].sum.nan?, [[1],[2]].sum([]), ["a","b"].sum(""), [1,2].sum(10), [].sum, [].sum(5), [1r, 2].sum, [2**70, 1].sum, [2**62, 2**62].sum]
end
r << begin
  ["a", 1].sum rescue $!.class
end
r << begin
  [{a: 0.1, b: 0.2, c: 0.3}.sum { |k, v| v }, (1..10).sum { |x| x * 0.1 }, [0.1, 0.2, 0.3].sum { |x| x == 0.3 ? 1r : x }, [0.1] .sum { 2 }]
end
r << begin
  2.times.map { begin; [0.1, 0.2, nil].sum { |x| x.nil? ? raise("no") : x }; rescue RuntimeError; [0.1, 0.2, 0.3].sum { |x| x }; end }
end
r << begin
  def fsum(*r) = r.sum { |x| x * 1.0 }; [fsum(0.1, 0.2, 0.3), fsum(1, 2)]
end
r << begin
  xs = [0.1, 0.2, 0.3]
  [xs.sum { |x| x * 1.0 }, [1, 0.1, 0.2, 0.3].sum { |x| x }, [1e308, 1e308].sum { |x| x * 1.0 }, [1e308, 1e308, -1e308].sum { |x| x * 1.0 },
   [Float::INFINITY, 1.0].sum { |x| x + 1.0 }, [1e100, 1.0, -1e100].sum { |x| x * 1.0 }, [0.1, 1, 0.2, 0.3].sum { |x| x }, [0.1]*0, [0.3, 0.3, 0.1, 2**70].sum { |x| x },
   (1..10).sum { |x| x * 0.1 }, xs.sum { |x| break 7.0 if x > 0.25; x * 1.0 }, [Float::NAN, 1.0].sum { |x| x * 1.0 }.nan?]
end
r
