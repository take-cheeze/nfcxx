# Fused: a comparison right before the JMPIF or JMPNOT that tests its result. Integer results, and the slow path's truth
# of whatever the runtime or a program operator gives (a Float, a String, an operator that returns nil or an object).
class Box
  def initialize(v)
    @v = v
  end

  def <(o)
    @v < 0 ? nil : (@v < o ? :yes : false)
  end

  def ==(o)
    @v == o ? 0 : nil
  end
end
def count(lim)
  n = 0
  i = 0
  while i < lim
    n += 1 if i == 3
    n += 10 unless i >= 5
    n += 100 if i > 7
    n += 1000 while false
    i += 1
  end
  n
end
def tests(x)
  r = []
  r << (x < 2 ? :lt : :ge) << (x <= 2 ? :le : :gt) << (x > 2 ? :gt : :le) << (x >= 2 ? :ge : :lt) << (x == 2 ? :eq : :ne)
  r << (2 < x ? :a : :b) << (x == 2.0 ? :feq : :fne)
  r
end
r = [count(10), count(0)]
r << tests(1) << tests(2) << tests(3) << tests(2.0) << tests(1.5)
r << ("a" < "b" ? 1 : 2) << ("b" == "b" ? 1 : 2)
b = Box.new(1)
r << (b < 5 ? :t : :f) << (b < 0 ? :t : :f) << (Box.new(-1) < 5 ? :t : :f) << (b == 1 ? :t : :f) << (b == 2 ? :t : :f)
k = 0
r << (k == 0 ? :zero : :nonzero)
r
