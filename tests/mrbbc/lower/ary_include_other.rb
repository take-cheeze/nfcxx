# ARY_INCLUDE with an include? of the program's own classes only: the literal arrays stay fused (their include? is Array's),
# and the classes' instances get the program's methods (Lim's takes a Float, which a call may pass unboxed).
class Bag
  def initialize(*a) = @a = a
  def include?(x) = [%w[u v].include?(x), @a.include?(x)]
end
class Lim
  def initialize(k) = @k = k
  def include?(x) = x * 2.0 > @k
end
def lim(l, y) = [l.include?(y * 1.5), [1.5, 3.0].include?(y * 1.5), [y, 4.5].include?(y + 0.5)]
def words(x) = %w[alpha beta].include?(x)
r = [words("beta"), words("u"), Bag.new("u", 1).include?("u"), Bag.new.include?(1), Bag.new(1).include?(1),
     lim(Lim.new(2.5), 1.0), lim(Lim.new(9.0), 2.0), lim(Lim.new(0.5), 4.0)]
r
