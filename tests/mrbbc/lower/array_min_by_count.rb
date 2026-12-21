# min_by(n) and max_by(n) with a block on an Array and a Hash (the n least or greatest by block value, as sort_by's order), the
# plain min_by and max_by beside them, and a class that defines min_by(n) of its own: its receiver is found first, the core
# receivers keep the builtin (the closed world must not bind the sends to the program's method).
class Ranking
  def initialize(items) = @items = items
  def min_by(n) = @items.sort_by { |x| -x }.first(n)
end

words = %w[apple fig bananas pear strawberry]
result = [
  words.min_by(2) { |w| w.size },
  words.max_by(2) { |w| w.size },
  words.min_by(0) { |w| w.size },
  words.min_by(10) { |w| w.size },
  { a: 3, b: 1, c: 2 }.min_by(2) { |_, v| v },
  { a: 3, b: 1, c: 2 }.max_by(1) { |_, v| v },
  words.min_by { |w| w.size },
  words.max_by { |w| w.size },
  [].min_by(3) { |x| x },
  Ranking.new([3, 1, 2]).min_by(2),
  words.min_by(nil) { |w| w.size },
]
result
