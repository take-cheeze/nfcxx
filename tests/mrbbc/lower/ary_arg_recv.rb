# Literal arrays passed to a method that only indexes the parameter, by a call with a receiver (vargs_sites of a SEND):
# an instance's method, a class method and self's; and a parameter that a method passes on whole to another method that
# only indexes it (vargs_pass). Calls the lowering cannot prove get arrays: another class's method of the name that keeps
# its argument, a builtin of the name, method_missing, a private method, a wrong count, and run-time redefinitions.
class Geo
  def self.dist(p, q)
    dx = p[0] - q[0]
    dy = p[1] - q[1]
    dx * dx + dy * dy
  end
  def self.near(p) = dist(p, [0, 0])
end
class Pt
  def initialize(x) = @x = x
  def dist(p, q) = (p[0] - q[0]).abs + (p[1] - q[1]).abs + @x
  # passed on: to self's method, to another class's method, after an index of it, and with a literal beside it
  def far(p, q) = dist(p, q) + 1
  def via_geo(p) = Geo.dist(p, [1, 1])
  def first_then(p) = p[0] * 100 + dist(p, [0, 0])
  def mixed(p) = dist([9, 9], p)
  # not passed on (an index after the pass, a pass in a loop, two passes): still right
  def then_index(p) = dist(p, [0, 0]) + p[1]
  def looped(p, n)
    t = 0
    i = 0
    while i < n
      t += dist(p, [i, i])
      i += 1
    end
    t
  end
  def twice(p) = dist(p, [0, 0]) + dist(p, [1, 1])
  def include?(a) = a[0] == @x
  def go(i) = self.dist([i, 1], [1, i])
  private def secret(a) = a[0]
end
# another class's method of the name keeps its argument
class Keep
  def dist(p, q)
    @p = p
    p.size + q.size
  end
  attr_reader :p
end
class Ghost
  def method_missing(name, *args) = "#{name}:#{args.inspect}"
  def respond_to_missing?(*) = true
end
def r1
  pt = Pt.new(10)
  kp = Keep.new
  a = [3, 4]
  i = 2
  out = [
    pt.dist([i, 1], [1, i]), Geo.dist([i, 1], [2, i]), Geo.near([3, 4]), pt.go(5),
    pt.far([1, 2], [3, 5]), pt.far(a, [0, 0]), pt.via_geo([4, 5]), pt.first_then([2, 3]), pt.mixed([1, 1]),
    pt.then_index([5, 6]), pt.looped([1, 2], 3), pt.twice([2, 2]),
    kp.dist([1, 2], [3]), kp.p,
    pt.include?([10, 1]), pt.include?([1, 10]), [[1, 2]].include?([1, 2]), [[1, 2]].include?([2, 1]),
    Ghost.new.dist([1, 2], [3]),
    pt.__send__(:dist, [1, 1], [0, 0]), pt.__send__(:far, [1, 1], [0, 0]), pt.__send__(:secret, [7]),
    [pt, kp].map { |o| o.dist([1, 2], [3, 4]) }
  ]
  out << (begin
    pt.secret([1, 2])
  rescue NoMethodError => e
    e.class
  end)
  out << (begin
    pt.dist([1, 2])
  rescue ArgumentError => e
    e.class
  end)
  out << (begin
    nil.dist([1, 2], [3, 4])
  rescue NoMethodError => e
    e.class
  end)
  out
end
out = r1
# a loop of the main program
t = 0
pt = Pt.new(1)
j = 0
while j < 20
  t += pt.dist([j, 1], [2, j]) + Geo.dist([j, 0], [0, j]) + pt.far([j, j], [1, 2])
  j += 1
end
out << t
# run-time redefinitions: Pt#dist keeps the array (far's pass gets one, made once), then indexes it again
class Pt
  def dist(p, q)
    @kept = p
    p.size * 100 + q[0]
  end
  def kept = @kept
end
pt2 = Pt.new(0)
x = pt2.far([1, 2, 3], [4])
out << x << pt2.kept << pt2.dist([5], [6]) << pt2.kept
class Pt
  def dist(p, q) = p[1] - q[1]
end
out << pt2.far([1, 2], [3, 4]) << pt2.dist([7, 8], [9, 1])
def Geo.dist(p, q) = p.frozen?
out << Geo.near([1, 2]) << Geo.dist([1], [2])
out
