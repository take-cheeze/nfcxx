# RECV_GUARD at a call whose operand the escape analysis watches, and at one whose value a Float operator reads: the arm of a
# known method records what the lookup would have (an accessor keeps nothing, a method that stores its argument does).
class Point
  attr_accessor :x, :y, :next_point
  def initialize(x, y)
    @x = x
    @y = y
  end
  def scaled(k) = Point.new(@x * k, @y * k)
  def norm = @x * 0.5 + @y
  def keep(o)
    @next_point = o
    self
  end
end
class Spot
  attr_reader :x
  attr_writer :next_point
  def initialize = @x = 2.5
  def norm = 1
end
class Odd
  def x = "odd"
  def norm = nil.to_a
end
def sliding?(p) = p.x < 4 || p.x != p.y
def mid(p, q) = (p.x + q.x) * 0.5
def total(ps) = ps.inject(0.0) { |s, p| s + p.x * 2 + p.norm }
def chain(n)
  head = Point.new(0, 0)
  n.times { |i| head = Point.new(i, i + 0.5).keep(head) }
  sum = 0
  while head
    sum += head.x
    head = head.next_point
  end
  sum
end
def store(p, q)
  p.next_point = q
  q.x
end
def churn(p, n)
  s = 0.0
  n.times { |i| s += store(p, Point.new(i, 1)) + p.scaled(2).norm }
  [s, p.next_point.x]
end
a = Point.new(1, 2)
b = Point.new(5.5, 5.5)
r = [sliding?(a), sliding?(b), sliding?(Point.new(7, 8)), mid(a, b), mid(b, Spot.new), total([a, b, Spot.new])]
r << chain(300) << churn(a, 300) << store(Spot.new, b) << a.scaled(3).scaled(0.5).norm
r << (begin; total([a, Odd.new]); rescue => e; e.class; end) << (begin; mid(a, nil); rescue => e; e.class; end)
r << (begin; sliding?(3); rescue => e; e.class; end) << a.next_point.next_point
r
