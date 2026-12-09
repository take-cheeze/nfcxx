# Literal arrays passed to a method that only indexes the parameter (vargs): a self call gives the items as values, with
# no array, and the method reads them from its own slot. Other calls of the same method (with a receiver, through
# __send__, from a method defined later) still pass arrays, and a method whose parameter escapes takes the arrays as before.
def dist(p, q)
  dx = p[0] - q[0]
  dy = p[1] - q[1]
  dx * dx + dy * dy
end
# constant indexes past the end, negative ones, and register indexes (in range, past the end, negative, not an Integer)
def pick(a, i)
  [a[0], a[3], a[-1], a[-4], a[i], a[i + 1], a[-i - 1]]
end
def pick_any(a, i) = a[i]
def first2(a, b) = a[0] + b[0]
# a parameter that escapes: stored, returned, passed on, reassigned, read by size, or read through a local
def keep(a)
  @kept = a
  a[0]
end
def back(a) = a
def pass_on(a) = back(a)[1]
def again(a)
  a = [a[1], a[0]]
  a[0]
end
def sized(a) = a.size + a[0]
def aliased(a)
  b = a
  b[0]
end
# the other parameters: a default, a rest, a block parameter and a yield (the indexed parameter is a required one)
def with_default(a, b = 10) = a[1] + b
def with_rest(a, *r) = a[0] + r.size
def with_block(a, &blk) = blk.call(a[0]) + a[1]
def yielder(a) = yield(a[1])
def kw(a, k: 2) = a[0] * k
# a default value that indexes the parameter
def def_from(a, b = a[1]) = a[0] + b
# a parameter indexed in a loop and in both arms of a branch
def sum_loop(a, n)
  t = 0
  i = 0
  while i < n
    t += a[i]
    i += 1
  end
  t
end
def branch(a, f) = f ? a[0] : a[2]
# an item that is a String: the collector must keep it while the method allocates
def label(a, b) = a[0] + "-" + b[1] + "-" + a[1].to_s
class Pt
  def initialize(x) = @x = x
  def off(v) = @x + v[0] * 10 + v[1]
  def go(i) = off([i, 1]) + dist([i, 0], [0, i])
end
def r1
  i = 2
  [
    dist([i, 1], [2, i]), dist([1.5, 2], [0.5, 1]),
    pick([1, 2, 3], 1), pick([1, 2, 3], 2), pick([:x], 0), pick([nil, false, 7, 8, 9, 10, 11, 12], 6),
    pick_any([4, 5, 6], 1..2), pick_any([4, 5, 6], -2), pick_any([4, 5, 6], 5),
    first2([1], [2]),
    keep([3, 4]), @kept, pass_on([5, 6]), again([7, 8]), sized([1, 2, 3]), aliased([9, 1]),
    with_default([1, 2]), with_default([1, 2], 3), with_rest([5]), with_rest([5], 1, 2), with_block([3, 4]) { |x| x * 2 },
    yielder([1, 2]) { |x| x + 100 }, kw([3]), kw([3], k: 5), def_from([1, 2]), def_from([1, 2], 7),
    sum_loop([1, 2, 3, 4], 4), sum_loop([1, 2, 3, 4], 2), branch([1, 2, 3], true), branch([1, 2, 3], false),
    label(["a", 1], ["b", "c"]), Pt.new(5).go(3), Pt.new(1).off([2, 3]),
    __send__(:dist, [3, 4], [0, 0]), dist(*[[1, 1], [0, 0]])
  ]
end
out = r1
# a wrong count still raises (the request is taken before the count is checked)
err = begin
  dist([1, 2])
rescue ArgumentError => e
  e.class
end
after = dist([4, 4], [1, 0])
t = 0
i = 0
while i < 1000
  t += dist([i, 1], [2, i]) + pick([i, i + 1, i + 2], 1)[4]
  i += 1
end
# redefined at run time: the self calls find the new method and pass it arrays, then one that indexes again
def dist(p, q) = [p.class, q.size]
r2 = dist([1, 2], [3])
def dist(p, q) = p[1] * q[0]
r3 = dist([1, 2], [3])
r4 = Pt.new(1).go(2)
[out, err, after, t, r2, r3, r4]
