# rotate!(n) of a short Array goes round by one copy (mrbbc_send_more); longer ones by three reversals. Counts of every sign
# and size, a Float and a String as the count, a frozen Array, a subclass, and an Array of Floats.
out = []
[0, 1, 2, 5, 16, 32, 33, 40].each do |n|
  [-41, -3, -1, 0, 1, 2, 7, 8, 31, 32, 33, 100].each do |k|
    a = Array.new(n) { |i| i }
    r = a.rotate!(k)
    out << [n, k, a[0], a[-1], r.equal?(a)]
  end
end
p out.size, out.select { |n, _, _, _, same| n > 0 && !same }, out[13..20], out[60..66], out[84..88]
a = [1.5, 2.5, :x, "s", nil, [1]]
p a.rotate!(2), a.rotate!(-2), a.rotate!(1.9), (a.rotate!("1") rescue "type"), (a.rotate!(nil) rescue "type")
p(([1, 2, 3].freeze.rotate!(1) rescue "frozen"), [].rotate!(3), [9].rotate!(-5))
class Ring < Array; end
r = Ring.new([1, 2, 3, 4])
p r.rotate!(3), r.class
f = [1.0, 2.0, 3.0, 4.0, 5.0]
f.rotate!(8)
p f, f.sum
0
