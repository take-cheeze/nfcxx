# ITER_RANGE_STEP: Integer#step going up steps small Integers in the lowered code; a step down, the end, a next past the
# small range, a Float and a Range's step are the runtime's step or the call.
class Walk
  def step(a, b = 1)
    yield a + b
    :own
  end
end
def up(a, b)
  out = []
  r = a.step(b) { |x| out << x }
  [out, r]
end
def by(a, b, s)
  out = []
  r = a.step(b, s) { |x| out << x }
  [out, r]
end
def nest(n)
  s = 0
  1.step(n, 2) { |y| y.step(n) { |x| s += x * y } }
  s
end
def brk(a, b, s)
  out = []
  v = a.step(b, s) do |x|
    next if x.odd?
    out << x
    break x * 100 if x > 6
  end
  [out, v]
end
def first_over(n)
  3.step(99, 4) { |x| return x if x * x > n }
  nil
end
def grow(a)
  out = []
  a.step(a + 9, 3) { |x| out << x; a = x * 2 }
  [out, a]
end
p up(1, 4), up(4, 4), up(5, 4), up(-3, 0)
p by(0, 10, 3), by(0, 9, 3), by(10, 0, -3), by(-9, 9, 6), by(5, 1, 1), by(1, 5, -1), by(1, 3, 100)
p nest(9)
p brk(0, 20, 1), brk(1, 20, 2)
p first_over(200), first_over(100000)
p grow(1)
big = 4611686018427387903
p up(big - 2, big)
p up(big - 1, big + 2)
p by(big - 4, big, 3)
p by(big - 4, big + 4, 3)
p by(1, big, big - 1)
p by(-big - 3, -big, 2)
p by(1, 3, 0.5), by(1.0, 2.0, 1)
p Walk.new.step(1, 2) { |x| p x }
begin
  1.step(5, 0) { |x| break p(x) }
rescue ArgumentError => e
  p e.class
end
:done
