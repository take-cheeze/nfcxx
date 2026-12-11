# Float items of Arrays kept unboxed: stores of operator results into a literal Array (w[j] += ..., a[i] = x * y), reads
# of them by operators and by everything else (a value read, inspect, each, map, sort, dup, ==, hash, join, nested in another
# Array or a Hash), identity of an item read twice, and the paths that keep boxing (frozen, growing, Hash, Array.new)
def train(n)
  w = [0.125, -0.25, 0.375, 0.0625]
  data = [[0.0, 0.0, 1.0, 0.0], [1.0, 0.0, 1.0, 1.0], [0.0, 1.0, 1.0, 1.0], [1.0, 1.0, 1.0, 1.0]]
  e = 0
  while e < n
    data.each do |row|
      s = 0.0
      j = 0
      while j < 3
        s += w[j] * row[j]
        j += 1
      end
      err = row[3] - (s > 0.5 ? 1.0 : 0.0)
      j = 0
      while j < 3
        w[j] += 0.0625 * err * row[j]
        j += 1
      end
    end
    e += 1
  end
  w.map { |v| (v * 1024).round }
end

def scale_all(a, k)
  i = 0
  while i < a.size
    a[i] = a[i] * k
    i += 1
  end
  a
end

def products
  a = [1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5, 9.5, 10.5]  # past the inline items
  i = 0
  while i < 10
    a[i] = a[i] * a[i] - 1.0
    a[-1 - i] = a[-1 - i] + 0.5
    i += 1
  end
  a
end

r = []
r << train(20)
# a store, then reads by an operator, by a value read (boxed once: the same object twice), by inspect
a = [1.0, 2.0, 3.0]
a[0] = a[1] * 4.0
a[2] += 0.25
x = a[0]
r << x << x.equal?(a[0]) << (a[0].object_id == a[0].object_id) << a[0] + a[2] << a.inspect
# a value read before the store keeps the old Float
b = [10.0, 20.0]
old = b[0]
b[0] += 1.0
r << old << b[0] << (b[0] > old) << (b[1] < b[0])
# the runtime reads the Array: each, map, sort, dup, ==, hash, join, include?, index, first, last, to_s
c = [0.5, 1.5, 2.5]
c[1] = c[0] * 3.0
c[2] = c[2] / 2.0
t = 0.0
c.each { |v| t += v }
r << t << c.map { |v| v * 2.0 } << c.sort << c.dup << (c == [0.5, 1.5, 1.25]) << (c.hash == [0.5, 1.5, 1.25].hash)
r << c.join(",") << c.include?(1.25) << c.index(1.5) << c.first << c.last << c.to_s << c.reverse << c.min << c.max
# after the runtime has read it, stores box as before
c[0] = c[1] * 2.0
r << c << c[0]
# an Array inside another one and in a Hash, stored into after
d = [1.0, 2.0]
outer = [d, [d]]
h = { k: d }
d[1] = d[0] * 7.0
r << outer << h << outer.flatten << h[:k][1]
# frozen, growing, a Hash and an Array.new receiver keep the ordinary paths
e = [1.0, 2.0]
e[3] = e[0] * 2.0
f = { 0 => 1.0 }
f[0] = f[0] * 3.0
g = Array.new(3, 0.5)
g[1] = g[0] * 6.0
r << e << f << g
# Integers and mixed items, nil
m = [1, 2.0, nil]
m[0] = m[0] * 3
m[1] = m[1] * 3
m[2] = 2.0 * 3
r << m << m[0] + m[1] + m[2]
r << scale_all([1.0, 2.0, 3.0], 0.5) << scale_all([1, 2], 3) << products
# a literal made in a loop, stores and reads in it
s = 0.0
k = 0
while k < 100
  v = [k * 0.5, 1.0]
  v[1] = v[0] * v[1] + 0.25
  v[0] += v[1]
  s += v[0] + v[1]
  k += 1
end
r << s
# an item read twice by the runtime and by a value read gives one object
n = [3.0]
n[0] = n[0] * 2.0
y = n[0]
z = n.first
r << y.equal?(z) << y.equal?(n[0])
r
