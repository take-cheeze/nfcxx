# ARY_INCLUDE with an argument that further instructions work out: instance variables, constants, literals, interpolations, sums
# of Strings and calls with blocks. The items are read before the argument is worked out, which may change their variables,
# raise, break out of a block or run the same method again.
LIMIT = 3
class Box
  attr_accessor :v
  def initialize(v) = @v = v
  def iv(a) = [a, 2].include?(@v)
  def iv_word = %w[a bb].include?(@v)
  def set(a) = [@v, a].include?(change)
  def change
    @v = :changed
    1
  end
end
def const(a) = [a, 2].include?(LIMIT)
def lit(a) = [a, "y"].include?("x")
def words(x) = %w[a bb].include?("b" + x)
def inter(x) = %w[a b1].include?("b#{x}")
def blk(a, x) = [a, 2].include?(x.find { |y| y > 1 })
def assign(a) = [a, 2].include?([5, 6].each { |y| a = y }.size + a - 2)
def out(a, x)
  x.each { |y| return :out if [a, y].include?(x.map { |z| z == 0 ? (break 7) : z }) }
  :none
end
def far_index(a, b, x) = [a, b, 9][x.count { |y| y }]
def again(n) = [n, 0].include?(n > 3 ? n : ([again(n + 1)].map { |t| t ? n : -1 }.first))
def rec(n) = n == 0 ? 0 : [n, "k"].include?([rec(n - 1)].map { |t| t.is_a?(Integer) ? n : t }[0]) ? n : :bad
def err(a, x)
  [a, 2].include?(x.each { |y| raise(ArgumentError, "stop") })
rescue ArgumentError => e
  e.message
end
def loop_it(xs)
  n = 0
  xs.each { |x| n += 1 if ["p", "q"].include?(xs.select { |y| y == x }.first) }
  n
end
b = Box.new(2)
r = [b.iv(1), Box.new(3).iv(1), Box.new("bb").iv_word, Box.new(:bb).iv_word, b.set(5), b.set(1), b.v, Box.new(1).set(0)]
r << const(3) << const(1) << lit("x") << lit(1) << words("b") << words("c") << inter(1) << inter(2)
r << blk(3, [1, 3]) << blk(3, [1]) << blk(nil, [1]) << assign(6) << assign(5) << out(1, [0]) << out(7, [0]) << out(1, [1])
r << far_index(1, 2, [1]) << far_index(1, 2, []) << far_index(1, 2, [1, 1, 1]) << again(1) << rec(5) << err(1, [1]) << loop_it(%w[p x q p])
r
