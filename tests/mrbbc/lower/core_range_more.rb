# Range#cover? of a Range, overlap?, %, endless counts, step, and upto of Strings.
r = []
r << begin
  [(1..5).cover?(2..3), (1..5).cover?(1...6), (1..5).cover?(1..6), (1...5).cover?(1..5), (1...5).cover?(1...5), (1..5).cover?(3..2), (1..).cover?(3..), (1..5).cover?(3..), (nil..5).cover?(..3), ("a".."d").cover?("b".."c"), (1.0..2.0).cover?(1.5..1.7), (1..5).cover?(0..2)]
end
r << begin
  [(1..3).overlap?(3..4), (1...3).overlap?(3..4), (1..3).overlap?(4..5), (1..).overlap?(..0), (1..).overlap?(..1), (1..3).overlap?(2...2), (3..1).overlap?(1..3)]
end
r << begin
  (1..3).overlap?(3) rescue [$!.class, $!.message]
end
r << begin
  [((1..10) % 3).to_a, (1..nil).size, (1..).count, (1..3).reverse_each.to_a, 1.0.step(2.0, 0.5).to_a, 1.step(2, 0.25).to_a, 1.0.step(3).to_a, 2.0.step(1.0, -0.5).to_a, 0.1.step(0.5, 0.1).to_a]
end
r << begin
  ["a".upto("e").to_a, "8".upto("11").to_a, 1.upto(4).map { |x| x * 2 }, 4.downto(1).to_a, 1.downto(4).to_a, 5.downto(2).with_index.to_a]
end
r << begin
  r = []; x = "a".upto("c") { |c| r << c }; [r, x]
end
r
