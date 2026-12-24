# Arrays the runtime makes with a known small size keep their items in the same allocation (new_ary_value): made at the sizes around the
# limit, then grown, shrunk, replaced, sorted, frozen, copied and of a subclass, with garbage made between.
class MyAry < Array
end
def churn = 50.times { |i| "x#{i}" * 3 }
r = []
[0, 1, 2, 7, 8, 9, 17].each do |n|
  src = (0...n).to_a
  a = src.map { |x| "s#{x}" }
  churn
  a << "more"
  b = src.select { |x| x.odd? }
  b.unshift(-1)
  c = src.map { |x| x * 1.5 }
  c.concat([nil, :z])
  d = a.dup
  d.pop
  d.shift
  d.insert(0, "in")
  e = src[1..]
  e&.push(9, 8, 7, 6, 5, 4, 3, 2, 1)
  e&.sort!
  f = src.map { |x| -x }
  f.replace([1, 2, 3])
  g = src.map { |x| [x] }
  g.delete_at(0)
  g.clear
  g << n
  h = (src + [n]).reverse
  h[12] = :far
  churn
  r << [a, b, c, d, e, f, g, h]
end
m = MyAry.new
12.times { |i| m << i }
x = [3, 1, 2].map { |v| v }.freeze
r << [m.to_a, m.map { |v| v + 1 }.class, x.dup << 4, x.frozen?]
nest = [1, 2].map { |v| [v, v].map { |w| [w].map { |z| z } } }
churn
r << nest
r
