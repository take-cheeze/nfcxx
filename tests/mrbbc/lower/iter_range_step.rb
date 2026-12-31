# ITER_RANGE_STEP: each's loop steps a Range of small Integers in the lowered code; the last value, a Range of other bounds,
# an Array, a Hash and a program's own each are the runtime's step or the call.
class Seq
  def initialize(n) = @n = n
  def each
    i = 0
    while i < @n
      yield i * 2
      i += 1
    end
    self
  end
end
def walk(c)
  out = []
  r = c.each { |x| out << x }
  [out, r.equal?(c)]
end
def sum(a, b)
  s = 0
  (a..b).each { |x| s += x }
  s
end
def sumx(a, b)
  s = 0
  (a...b).each { |x| s += x }
  s
end
def first_over(a, b, n)
  (a..b).each { |x| return x if x * x > n }
  nil
end
def nest(n)
  s = 0
  (1..n).each { |y| (y..n).each { |x| s += x * y } }
  s
end
def brk(a, b)
  out = []
  (a..b).each do |x|
    next if x.odd?
    out << x
    break if x > 6
  end
  out
end
p walk(1..4), walk(1...4), walk(3..3), walk(3...3), walk(5..1), walk(-2..2)
p walk([1, 2]), walk({ a: 1 }), walk(Seq.new(3))
p sum(1, 100), sum(5, 5), sum(6, 5), sumx(1, 100), sumx(5, 5)
p first_over(1, 50, 200), first_over(1, 5, 200)
p nest(6)
p brk(1, 20)
big = 4611686018427387903
p walk((big - 2)..big)
p walk((big - 1)..(big + 2))
p walk((-big - 3)..(-big))
begin
  (1.5..3.0).each { |x| p x }
rescue TypeError
  p :type_error
end
p sum(1, 3)
