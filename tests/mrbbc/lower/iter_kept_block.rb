# `each` and `map` of a class of the program that keep the block: the frame that made it is gone when the block runs again
class Keep
  def each(&b)
    @b = b
    self
  end
  def map(&b)
    @m = b
    self
  end
  def run(x)
    @b.call(x)
  end
  def runm(x)
    @m.call(x)
  end
end
def count(k)
  n = 5
  k.each { |x| n += x }
  n
end
def both(k)
  n = 5
  k.map { |x| n += x }
  n += 100
  k
end
def nested(k, list)
  t = 1
  list.each { |y| k.each { |x| t += x + y } }
  k
end
def fill(n)
  a = 77
  n.times { |i| a += i }
  a
end
k = Keep.new
out = [count(k)]
fill(5)
out << k.run(1) << k.run(2)
both(k)
fill(6)
out << k.runm(1) << k.runm(2)
nested(k, [10, 20])
fill(7)
out << k.run(1) << k.run(1)
out
