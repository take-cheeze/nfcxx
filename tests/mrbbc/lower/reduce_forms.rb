# reduce and inject with a block (with and without a start), of an Array, a Hash's pairs and a Range of Integers, the
# blockless reduce(:sym) and reduce(init, :sym), a Symbol block, and find_index with a block or a value
class Money
  attr_reader :cents
  def initialize(cents)
    @cents = cents
  end
  def +(other)
    Money.new(@cents + other.cents)
  end
end
r = []
r << [1, 2, 3].reduce { |s, x| s + x } << [1, 2, 3].reduce(10) { |s, x| s * x } << [].reduce { |s, x| s } << [].reduce(4) { |s, x| s }
r << [7].reduce { |s, x| raise "not called" }
digits = [3, 0, 7]
r << digits.reduce(0) { |a, d| a * 10 + d }
r << (1..5).reduce { |s, x| s * x } << (1...1).reduce(:+) << (1..4).inject(:+) << (1..4).reduce(100, :-)
h = { a: 1, b: 2, c: 3 }
r << h.reduce(0) { |s, (k, v)| s + v } << h.inject([]) { |acc, kv| acc + kv } << h.reduce { |a, b| a + b }
r << [1, 2, 3].reduce(:+) << [2, 3].inject(:*) << [1, 2].reduce(10, :+) << %w[a b c].reduce(:+) << [[1], [2]].reduce(:+)
r << [1, 2, 3].reduce(&:+) << ["x", "y"].inject("w", :+) << [1, 6, 3].reduce { |m, x| [m, x].max }
r << [Money.new(5), Money.new(7)].reduce(Money.new(1)) { |s, m| s + m }.cents << [Money.new(2), Money.new(9)].reduce(:+).cents
r << [1, 2, 3, 4].reduce(0) { |s, x| break s * 100 if x == 3; s + x }
r << [5, 3, 9].find_index { |x| x > 4 } << [5, 3, 9].find_index { |x| x > 9 } << [5, 3, 9].find_index(9) << [5].find_index(1)
r << { a: 1, b: 2 }.find_index { |k, v| v == 2 } << (10..20).find_index { |x| x % 7 == 0 } << (1..3).find_index(2)
r << [4, 5, 6].index { |x| x == 6 } << [4, 5, 6].index(5)
r << [4, 5, 6].find_index { |x| break :stop if x == 5; false }
r
