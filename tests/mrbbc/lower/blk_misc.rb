# count, none?, delete_if, sort and sort! with a block, inject, each_cons and Integer#step with a block
r = []
r << [1, 2, 3, 4].count { |x| x.even? } << [].count { |x| x }
r << [1, 3].none? { |x| x.even? } << [1, 2].none? { |x| x.even? } << [].none? { |x| x }
a = [1, 2, 3, 4, 5, 6]
r << a.delete_if { |x| x % 3 == 0 } << a
h = { a: 1, b: 2, c: 3 }
r << h.delete_if { |k, v| v == 2 } << h
r << [3, 1, 2].sort { |x, y| y <=> x } << ["bb", "a", "ccc"].sort { |x, y| x.size <=> y.size }
c = [5, 3, 9]
r << c.sort! { |x, y| x <=> y } << c
r << [1, 2, 3].inject { |s, x| s + x } << [1, 2, 3].inject(10) { |s, x| s * x } << [].inject { |s, x| s } << [].inject(4) { |s, x| s }
cons = []
[1, 2, 3, 4].each_cons(2) { |p| cons << p }  # its value is the receiver in CRuby (and here), nil in the pinned mruby
r << cons
cons2 = []
[1, 2].each_cons(3) { |p| cons2 << p }
r << cons2
st = []
r << 1.step(10, 3) { |i| st << i } << st
st2 = []
10.step(1, -4) { |i| st2 << i }
r << st2
st3 = []
3.step(5) { |i| st3 << i }
r << st3
first = [5, 6, 7].each_cons(2) { |p| break p }
r << first
r << [4, 5, 6].count { |x| break x * 10 if x == 5; true }
r
