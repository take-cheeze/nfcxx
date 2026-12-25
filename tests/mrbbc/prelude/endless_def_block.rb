# an endless def without parentheses whose body reads its block after other work, or has local variables
class Base
  def three = yield(3)
  def two = 2
end
class Walk < Base
  def each = [1, 2].each { |x| yield x }
  def twice = [yield(1), yield(2)]
  def first = yield 5
  def given = two && block_given?
  def three = [0, super]
  def two = 1 + super
  def local = (a = 4; [a, two].map { |x| x + a })
end
out = []
w = Walk.new
w.each { |x| out << x }
out << w.twice { |x| x * 10 } << w.first { |x| x + 1 } << w.given << w.given {} << w.three { |x| x } << w.two << w.local
p out
