# SPLAT_COUNTS: a builtin called with a splat of arguments that no form of its own takes (`a.first(*n)`): the call of the
# count the Array has when it runs, none to four. The elements go to the call's own registers, so the values around the
# call (x, the receiver, the Array splatted) are as before after it.
def t
  yield
rescue ArgumentError, TypeError, IndexError => e
  [e.class, e.message]
end
a = [1, 2, 3, 4]
n0 = []
n1 = [2]
s = "hello"
out = []
out << a.first(*n0) << a.first(*n1) << a.last(*n0) << a.last(*n1)
out << (1..5).first(*n1) << a.take(*n1) << a.drop(*n1) << a.rotate(*n0) << a.rotate(*n1)
out << a.join(*n0) << a.join(*["-"]) << a.include?(*[3]) << a.index(*[3]) << a.min(*n0) << a.max(*n0)
out << s.center(*[9]) << s.center(*[9, "*"]) << s.ljust(*[7, "."]) << s.index(*["l"]) << s.index(*["l", 3])
out << s.sub(*["l", "L"]) << s.tr(*["el", "ip"]) << s.split(*["l"]) << s.split(*["l", 2]) << s.upcase(*n0)
out << 5.between?(*[1, 6]) << 5.to_s(*[2]) << 255.to_s(*n0) << 5.5.round(*n0)
out << { a: 1 }.fetch(*[:a]) << { a: 1 }.fetch(*[:b, 9]) << { a: 1 }.key?(*[:a]) << [[1, 2], [3, 4]].flatten(*[1])
x = [3, 1, 2]
args = [1]
y = x.first(*args)
out << [x, args, y] << t { x.fetch(*[9]) } << x.fetch(*[9, :none])
# an Array made at the call, and one that changes between two calls of the same site
def pick(ary, *n) = ary.first(*n)
out << pick(a) << pick(a, 3) << [[], [1], [2]].map { |c| a.last(*c) }
out
