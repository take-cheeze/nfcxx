# BIND_INLINE: a block without parameters takes any count of arguments without the runtime's bind, and a method whose
# frame the runtime makes (a rescue in its body) binds its required parameters in place. What still calls the runtime:
# another count (an ArgumentError for a method, nil or dropped values for a block), an Array to spread, keywords, and
# optional or rest parameters.
def each3
  yield
  yield 1
  yield 1, 2
  yield [3, 4]
end
def guarded(a, b)
  Integer(a) + b
rescue ArgumentError, TypeError => e
  e.class
end
def none
  yield
rescue StandardError => e
  e.message
end
def opt(a, b = 5)
  a + b
rescue TypeError
  :type
end
def rest(a, *r)
  [a, r]
rescue TypeError
  :type
end
def kw(a, k: 2)
  a * k
rescue TypeError
  :type
end
n = 0
each3 { n += 1 }
out = [n]
each3 { |x| out << x }
each3 { |x, y| out << [x, y] }
3.times { n += 10 }
[[1, 2], [3, 4]].each { n += 100 }
{ a: 1 }.each { n += 1000 }
out << n
out << guarded("4", 5) << guarded("x", 5) << guarded(nil, 1) << (guarded(1) rescue $!.class) << (guarded(1, 2, 3) rescue $!.class)
out << guarded(1, k: 2) rescue out << $!.class
out << none { 7 } << none { raise "inside" } << (none(1) { 7 } rescue $!.class)
out << opt(1) << opt(1, 2) << opt(1, nil) << rest(1) << rest(1, 2, 3) << kw(3) << kw(3, k: 4) << (kw(3, 4) rescue $!.class)
l = -> { :lam }
out << l.call << (l.call(1) rescue $!.class) << proc { :pr }.call(1, 2)
p out
0
