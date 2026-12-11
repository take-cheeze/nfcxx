# Methods specialized by argument types: entries of a method lowered with its parameters' facts (an Integer, a small
# Integer, a Float) for the call sites that prove them, and the generic entry for every other call.
def dot(ax, ay, bx, by) = ax * bx + ay * by
def clamp(x, lo, hi)
  if x < lo
    lo
  elsif x > hi
    hi
  else
    x
  end
end
def lerp(a, b, t) = a + (b - a) * t
def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)
def inc(x) = x + 1
def dec(x) = x - 1
def twice(x) = x * 2
def quot(a, b) = [a / b, a % b]
def add(a, b) = a + b

def retype(x, y)
  x = x.to_s if y > 0
  x * 2
end
def retype_blk(x)
  [1].each { x = "s" }
  x * 2
end
def swap_kinds(a, b)
  a, b = b, a
  a + b * 2
end
def with_blk(a, b, &blk) = blk ? blk.call(a + b) : a * b
class Shape
  def area(w, h) = w * h
  def scaled(w, h) = area(w * 2, h * 2)
end
class Square < Shape
  def area(w, h) = super(w, h) + 1
end
class Ghost
  def method_missing(name, *args) = [name, args.sum]
end

out = []
# Integers, small and not, and their overflow into boxed Integers and Bignums
s = 0
i = 0
while i < 200
  s += dot(i, i + 1, 3, 4)
  s += clamp(i, 10, 150)
  s -= lerp(i, 7, 2)
  i += 1
end
out << s
# each call twice, from a loop (a call site in a loop is worth an entry)
rep = 0
while rep < 2
  big = 4611686018427387903
  out << inc(big) << inc(1073741823) << inc(2147483647) << dec(-4611686018427387904) << dec(-1073741824)
  out << twice(big) << twice(1073741823) << twice(4611686018427387904) << twice(-4611686018427387905)
  out << dot(big, big, big, 2) << dot(9223372036854775807, 2, 3, 9223372036854775807)
  n = 1
  k = 0
  while k < 70
    n = twice(n)
    k += 1
  end
  out << n << inc(n) << dec(n)
  # Floats, mixed with Integers
  f = 0.0
  x = 0.0
  j = 0
  while j < 100
    f += dot(x, 1.5, 0.25, x)
    f += clamp(x, 0.5, 9.0)
    f += lerp(x, 2.0, 0.5)
    f += lerp(j, 2.0, 0.5)
    f += lerp(x, j, 3)
    x += 0.125
    j += 1
  end
  out << f
  out << clamp(0.0 / 0.0, 1.0, 2.0).nan? << clamp(1.0 / 0.0, 1.0, 2.0) << clamp(-1.0 / 0.0, 1, 2)
  out << quot(7, 2) << quot(-7, 2) << quot(7, -2) << quot(7.5, 2) << quot(-7, 2.0)
  begin
    quot(1, 0)
  rescue ZeroDivisionError => e
    out << e.class
  end
  # recursion: the entry of (small Integer) calls the one of (Integer)
  out << fib(20) << fib(20.0)
  # more argument kinds than entries
  out << add(1, 2) << add(1.5, 2.5) << add(1, 2.5) << add(1.5, 2) << add(big, 1) << add(big, 1.5).to_i << add(1.5, big).to_i
  out << add(2, big) << add("a", "b") << add([1], [2]) << add(10, 2**64)
  # a parameter set to another kind in the body loses its fact
  out << retype(3, 1) << retype(3, 0) << retype(1.5, 1) << retype(1.5, 0)
  out << retype_blk(3) << retype_blk(2.5)
  out << swap_kinds(1, 2.5) << swap_kinds(2.5, 1) << swap_kinds(1, 2)
  # a block parameter: blockless calls still specialize, a block goes to the generic entry
  out << with_blk(3, 4) << with_blk(3, 4) { |v| v + 100 } << with_blk(1.5, 2)
  # the wrong count: the generic entry raises
  begin
    inc(1, 2)
  rescue ArgumentError => e
    out << e.class
  end
  # send, method_missing, super and a subclass's override
  out << Shape.new.scaled(3, 4) << Square.new.scaled(3, 4) << Shape.new.scaled(1.5, 2) << Square.new.scaled(1.5, 2.0)
  out << Ghost.new.area(3, 4) << Shape.new.__send__(:area, 3, 4) << Square.new.__send__(:scaled, 1.5, 2)
  rep += 1
end
# a redefinition at run time: the next call takes the new method
class Calc
  def area2(w, h) = w * h
end
calc = Calc.new
r = []
m = 0
while m < 4
  r << calc.area2(m, 3) << calc.area2(1.5, m)
  if m == 1
    Calc.class_eval { define_method(:area2) { |w, h| "#{w}x#{h}" } }
  end
  m += 1
end
class Calc
  def area2(w, h) = w - h
end
r << calc.area2(5, 3) << calc.area2(5.5, 3)
out << r
out
