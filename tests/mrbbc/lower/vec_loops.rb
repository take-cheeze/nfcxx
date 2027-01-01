# VEC_LOOPS (tools/mrbbc/mrb_lower_vec.hpp): counted loops over Arrays of Integers, most of whose iterations run in code
# without tests. Each case is long enough for that code (more than a chunk, or less), and many break what it assumes part
# of the way: an item that is no small integer, a sum that overflows, a frozen or a short Array, a subclass with its own [].
def add3(a, b, c, n)
  i = 0
  while i < n
    c[i] = a[i] + b[i]
    i += 1
  end
  c
end

def sub_le(a, b, c, n)
  i = 0
  while i <= n
    c[i] = a[i] - b[i]
    i += 1
  end
  i
end

def total(a, n)
  s = 0
  i = 0
  while i < n
    s += a[i]
    i += 1
  end
  s
end

def total_from(a, i, n, s)
  while i < n
    s = s + a[i]
    i += 1
  end
  [s, i]
end

def dot_like(a, b, n)
  s = 0
  t = 100
  i = 0
  while i < n
    s = s + a[i] - b[i]
    t -= a[i] + 3
    i += 1
  end
  [s, t]
end

def scale(a, k, n)
  i = 0
  while i < n
    a[i] = a[i] + k - 1
    i += 1
  end
  a
end

def iota(a, n)
  i = 0
  while i < n
    a[i] = i + i
    i += 1
  end
  a
end

def copy(a, c, n)
  i = 0
  while i < n
    c[i] = a[i]
    i += 1
  end
  c
end

def fill(c, v, n)
  i = 0
  while i < n
    c[i] = v
    i += 1
  end
  c
end

def two_stores(a, c, d, n)
  i = 0
  while i < n
    c[i] = a[i] + 1
    d[i] = c[i] + 1
    i += 1
  end
  [c, d]
end

def last_kept(a, n)
  i = 0
  x = nil
  y = 0
  while i < n
    x = a[i]
    y = x + 1
    i += 1
  end
  [x, y, i]
end

def const_bound(a)
  s = 0
  i = 0
  while 1000 > i
    s += a[i]
    i += 1
  end
  s
end

def unused_sum(a, c, n)
  i = 0
  while i < n
    t = a[i] + 1
    c[i] = 7
    i += 1
  end
  c
end

class Odd < Array
  def [](i)
    i * 1000
  end
end

def mk(n, base = 0, step = 1)
  a = []
  i = 0
  while i < n
    a << base + i * step
    i += 1
  end
  a
end

def brief(a)
  [a.size, a[0], a[1], a[a.size / 2], a[-2], a[-1], a.sum]
end

def err
  yield
rescue => e
  e.class
end

BIG = 4611686018427387903  # the largest small integer of the 8-byte layout
out = []
n = 3000
a = mk(n)
b = mk(n, 5, 3)

out << brief(add3(a, b, mk(n), n))
out << brief(add3(a, b, mk(5), 5))             # fewer iterations than the fast code takes
out << brief(add3(a, a, a.dup, n))             # the same Array twice
c = a.dup
out << brief(add3(c, b, c, n))                 # in place
out << brief(add3(a, b, [], n))                # the store grows the Array
out << err { add3(a, b, mk(n).freeze, n) }
c = mk(n)
out << err { add3(a, mk(2000), c, n) } << brief(c) << c[1999] << c[2000]   # nil + ... at 2000
c = mk(n)
out << sub_le(a, b, c, n - 1) << brief(c)
out << total(a, n) << total(a, 0) << total(a, 7) << total(a, 8) << total(a, 9) << total(a, 513) << total(a, 1025)
out << err { total(a, n + 1) }
out << total_from(a, 10, n, 1) << total_from(a, -5, 20, 0) << total_from(a, 2990, n, 0) << total_from(a, 0, n, 0.5)
out << total_from(a, 0, n, BIG) << total_from(a, 0, n, BIG * 4) << total_from(a, 0, n, -BIG)
out << dot_like(a, b, n)

# items that are no small integers, at several places
[0, 1, 511, 512, 1000, 2998, 2999].each do |at|
  f = a.dup
  f[at] = 1.5
  out << total(f, n) << brief(add3(f, b, mk(n), n))
  g = a.dup
  g[at] = BIG
  out << total(g, n) << brief(add3(g, b, mk(n), n)) << brief(add3(g, g, mk(n), n))
  h = a.dup
  h[at] = nil
  c = mk(n)
  out << err { total(h, n) } << err { add3(h, b, c, n) } << brief(c) << c[at]
  c = mk(n)
  out << err { unused_sum(h, c, n) } << (at > 0 ? c[at - 1] : nil) << c[at]
end
# a sum that leaves the small range and comes back
g = mk(n)
g[100] = BIG
g[200] = -BIG
out << total(g, n)
g = mk(n, BIG - 10000)
out << total(g, n) << brief(add3(g, a, mk(n), n)) << brief(scale(g.dup, 20000, n)) << brief(scale(g.dup, -3, n))
out << err { scale(a.dup, nil, n) } << brief(scale(a.dup, 2.5, n)) << brief(scale(a.dup, BIG, n))
out << brief(iota(mk(n), n)) << brief(copy(b, mk(n), n)) << fill(mk(n), :x, n).uniq << fill(mk(n), 2.5, n).uniq
m = [nil, :s, "str", 1.5, BIG * 2, [1]] * 500
out << copy(m, mk(n), n).uniq
# Float items the lowered code keeps unboxed
w = [0.5, 1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5, 9.5, 10.5, 11.5]
i = 0
while i < 12
  w[i] = w[i] * 2.0
  i += 1
end
out << copy(w, mk(12), 12) << total(w, 12)
c, d = two_stores(a, mk(n), mk(n), n)
out << brief(c) << brief(d)
c = mk(n)
out << brief(two_stores(a, c, c, n)[0])
out << last_kept(a, n) << last_kept(a, 1) << last_kept(a, 0)
out << const_bound(a) << err { const_bound(mk(999)) }
o = Odd.new
i = 0
while i < 100
  o << i
  i += 1
end
out << total(o, 100) << brief(add3(o, o, mk(100), 100))
s = "x" * 100
out << err { total(s, 100) }
out << total({ 0 => 1, 1 => 2, 2 => 3, 3 => 4, 4 => 5, 5 => 6, 6 => 7, 7 => 8, 8 => 9, 9 => 10 }, 10)
out
