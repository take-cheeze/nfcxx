# Rest parameters walked by a block builtin (vrest_iter_site in mrb_lower.cpp): a `*a` whose body runs each, map, select,
# reject, inject, sum, count, any?, all?, each_with_index or each_with_object on it as an inlined loop walks the frame's
# registers, and the Array is made only where something reads it as one. Each method is checked with 0 to 10 arguments,
# around the frame's eight registers.
def total(*xs)
  s = 0
  xs.each { |x| s += x }
  s
end
def sum3(*xs) = xs.sum
def sum_blk(*xs) = xs.sum { |x| x * 2 }
def big(*xs) = xs.count { |x| x > 2 }
def acc(*xs) = xs.inject(0) { |m, x| m + x * 2 }
def acc0(*xs) = xs.inject { |m, x| m * 10 + x }
def sq(*xs) = xs.map { |x| x * x }
def ev(*xs) = [xs.select { |x| x.even? }, xs.reject { |x| x.even? }]
def anyall(*xs) = [xs.any? { |x| x > 5 }, xs.all? { |x| x < 9 }]
def ewi(*xs)
  t = 0
  xs.each_with_index { |x, i| t += x * i }
  t
end
def ewo(*xs) = xs.each_with_object([]) { |x, o| o << x if x.odd? }
def opt_rest(a, b = 2, *xs, c)
  s = a + b + c
  xs.each { |x| s += x }
  s
end
# the value of each is the Array (and the same one as the parameter after it)
def each_val(*xs) = xs.each { |x| x }
def each_same(*xs)
  e = xs.each { |x| x }
  [e.equal?(xs), e]
end
def each_after(*xs)
  xs.each { |x| x }
  xs << 0
  xs.size
end
# break, next and return from the block
def brk(*xs) = xs.each { |x| break x * 100 if x > 3 }
def nxt(*xs) = xs.map { |x| next 0 if x.odd?; x }
def ret(*xs)
  xs.each { |x| return x if x > 4 }
  :none
end
# mixed with the other uses that keep the count, and after one that makes the Array
def mixed(*xs)
  s = xs.size
  xs.each { |x| s += x }
  [s, xs[0], xs.sum]
end
def made_first(*xs)
  xs.push(1) if xs.size.odd?
  xs.map { |x| x + 1 }
end
def raises(*xs)
  xs.each { |x| raise "boom #{x}" if x == 3 }
  :ok
rescue => e
  e.message
end
def raises2(*xs) = xs.map { |x| x == 3 ? raise("boom #{x}") : x }
def strs(*xs) = xs.map { |x| "s#{x}" }.join(",")
def keyed(*xs, k: 1) = xs.map { |x| x * k }
def fwd_after(*xs)
  n = xs.count { |x| x > 1 }
  [n, ewo(*xs)]
end

out = []
(0..10).each do |n|
  a = (1..n).to_a
  out << [n, total(*a), sum3(*a), sum_blk(*a), big(*a), acc(*a), acc0(*a), sq(*a), ev(*a), anyall(*a), ewi(*a), ewo(*a)]
  out << [each_val(*a), each_same(*a), each_after(*a), brk(*a), nxt(*a), ret(*a), mixed(*a), made_first(*a)]
  r2 = begin
    raises2(*a)
  rescue => e
    e.message
  end
  out << [raises(*a), r2, strs(*a), keyed(*a, k: 3), fwd_after(*a)]
  out << opt_rest(1, *a) if n >= 1
end
out
