# ITER_RANGE_TEMP: `(a..b).each { }` whose Range nothing else reads makes no Range: the loop starts from the bounds. Bounds
# the loop is not for (Floats, a String, nil, big Integers) make the Range and take the call, and a Range that is
# read (each's value, a variable) is made as before.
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
def kept(a, b)
  s = 0
  r = (a..b).each { |x| s += x }
  [s, r, r.class]
end
def last_value(a, b)
  (a..b).each { |x| x }
end
def var(a, b)
  s = 0
  r = (a..b)
  r.each { |x| s += x }
  [s, r]
end
def first_over(a, b, n)
  (a..b).each { |x| return x if x * x > n }
  nil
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
def nest(n)
  s = 0
  (1..n).each { |y| (y...n).each { |x| s += x * y } }
  s
end
def raising(a, b)
  s = 0
  begin
    (a..b).each { |x| raise "at #{x}" if x == 3; s += x }
  rescue => e
    s = [s, e.message]
  end
  (a..b).each { |x| s << x } if s.is_a?(Array)
  s
end
def other(a, b)
  out = []
  (a..b).each { |x| out << x }
  out
rescue TypeError, ArgumentError => e
  e.class
end
def self_in(a, b)
  out = []
  (a..b).each { |x| out << [x, self.class] }
  out
end
big = 4611686018427387903
out = []
out << [sum(1, 100), sum(5, 5), sum(6, 5), sum(-3, 3), sumx(1, 100), sumx(5, 5), sumx(5, 4), sumx(-3, 3)]
out << [kept(1, 4), last_value(2, 3), var(1, 3), first_over(1, 50, 200), first_over(1, 5, 200), brk(1, 20), nest(6)]
out << [raising(1, 5), raising(4, 6), self_in(1, 2)]
out << [other(1.5, 3.0), other("a", "e"), other(1, "a"), other(nil, 3), other(big - 2, big), other(big - 1, big + 2)]
out << [other(-big - 3, -big), other(big, big), other(3, 2.5)]
n = 0
(1..(1 << 20)).each { |x| n += x & 1 }
out << n
t = 0
(0...3).each { |i| (i..2).each { |j| t += i * 10 + j } }
out << t
out
