# A program method named like a builtin iterator (sum, each_key) turns that name's iter_inline sites off: the calls dispatch
# as before, to the program's method or to the builtin. The other names still run as loops, nested too.
class Bag
  def initialize(xs)
    @xs = xs
  end

  def sum
    t = 100
    @xs.each { |x| t += yield(x) }
    t
  end

  def each_key
    @xs.each_with_index { |x, i| yield i }
    :bag
  end
end

def run(a)
  r = []
  r << a.sum
  r << Bag.new(a).sum { |x| x * 2 }
  ks = []
  r << { 1 => 2 }.each_key { |k| ks << k }
  r << Bag.new(a).each_key { |k| ks << k }
  r << ks
  r << a.select { |x| a.any? { |y| y > x } }
  r
end

run([1, 2, 3])
