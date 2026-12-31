# An unboxed body for a loop with indexing (mrb_lower_plans.hpp's ver_kernel_plan, VER_KERNEL): a loop of arithmetic,
# to_i, & | ^ >> % and Array reads and writes runs in a copy that keeps its Integers and Floats in registers, entered when
# the kinds of its inputs are the ones it was made for. Each case below gives the guard or the middle of the body
# something else (a receiver that is not an Array, a frozen one, an index outside it, an item of another kind, an
# overflow, a Float no Integer holds), so a fact kept too long would give a wrong value or a crash.

def span(dst, src, cmap, xs, ys, dist, px, py, x1, x2, off)
  x = x1
  while x <= x2
    ray = dist * xs[x]
    tx = (px + ray * ys[x]).to_i & 7
    ty = (py - ray * xs[x]).to_i & 7
    dst[off + x] = cmap[src[ty * 8 + tx]]
    x += 1
  end
  x
end

def column(dst, col, cmap, x, y1, y2, at, step, height, width)
  y = y1
  while y <= y2
    t = (at + (y - y1) * step).to_i % height
    c = col[t]
    dst[y * width + x] = cmap[c] if c
    y += 1
  end
  y
end

def mix(a, n, k)
  s = 0
  i = 0
  while i < n
    v = a[i]
    s = (s ^ (v >> 1)) | (v & k)
    a[i] = s % 251
    i += 1
  end
  s
end

def fsum(a, n)
  s = 0.0
  i = 0
  while i < n
    s += a[i] * 0.5
    a[i] = s
    i += 1
  end
  s
end

def grow(a, n, f)
  i = 0
  while i < n
    a[i] = a[i] * f + i
    i += 1
  end
  a
end

def brk(a, lim)
  i = 0
  s = 0
  while i < 100
    v = a[i]
    break if v > lim
    i += 1
    next if v & 1 == 0
    s += v
  end
  [i, s]
end

def trunc(a, n)
  i = 0
  o = []
  while i < n
    o[i] = (a[i] * 1.5).truncate
    i += 1
  end
  o
end

class Odd < Array
  def [](i)
    i * 2
  end
end

class Box
  def initialize; @h = {}; end
  def [](i); @h[i] || 3; end
  def []=(i, v); @h[i] = v; end
  def sum; @h.values.sum; end
end

def try
  yield
rescue => e
  e.class
end

xs = Array.new(16) { |i| i * 0.25 - 1.0 }
ys = Array.new(16) { |i| 1.5 - i * 0.125 }
src = Array.new(64) { |i| (i * 7) & 15 }
cmap = Array.new(16) { |i| 15 - i }
r = []
d = Array.new(40, 0)
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << d.dup
# an Integer where a Float was expected, a Float where an Integer was, and a bound that is a Float
d = Array.new(40, 0)
r << span(d, src, cmap, xs, ys, 3, 10, -4, 0, 15, 8) << d.dup
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 2, 9.5, 8) << d.sum
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0.0, 3, 8) }
# items of other kinds in the middle: an Integer, nil, a big Integer, a String
m = xs.dup; m[5] = 2; d = Array.new(40, 0)
r << span(d, src, cmap, m, ys, 3.5, 10.25, -4.5, 0, 15, 8) << d.sum
m = xs.dup; m[5] = nil
r << try { span(d, src, cmap, m, ys, 3.5, 10.25, -4.5, 0, 15, 8) } << d.sum
m = ys.dup; m[9] = 2**70
r << try { span(d, src, cmap, xs, m, 3.5, 10.25, -4.5, 0, 15, 8) } << d.sum
m = src.dup; m[3] = "s"; m[4] = 2.0; m[5] = nil
r << try { span(d, m, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) } << d.sum
# an index outside the Array (a read gives nil, a write grows it), a negative one, one past a small integer
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 10, 20, 8) }
d = Array.new(4, 0)
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << d
d = Array.new(40, 0)
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, -3, 3, 8) << d
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 3, -100) }
# a Float no Integer of the small range holds, an infinite one, not a number
r << try { span(d, src, cmap, xs, ys, 1e30, 10.25, -4.5, 0, 3, 8) } << d.sum
r << try { span(d, src, cmap, xs, ys, 3.5, 1e19, -4.5, 0, 3, 8) } << d.sum
r << try { span(d, src, cmap, xs, ys, 1.0 / 0, 10.25, -4.5, 0, 3, 8) }
r << try { span(d, src, cmap, xs, ys, 0.0 / 0, 10.25, -4.5, 0, 3, 8) }
# receivers that are not plain Arrays: frozen, a subclass with its own [], another class, a Hash, a String, nil
r << try { span(d.dup.freeze, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 3, 8) }
r << span(d, Odd.new(64, 1), Array.new(200) { |i| i }, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << d.sum
b = Box.new
r << span(b, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << b.sum
r << span(d, Box.new, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << d.sum
h = {}
r << span(h, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << h.size << h[9]
r << try { span(d, "abc", cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) }
r << try { span(d, src, nil, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) }
r << try { span(nil, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) }
# the same Array read and written
s2 = Array.new(64) { |i| i & 15 }
r << span(s2, s2, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << s2.sum

col = Array.new(32) { |i| i % 5 == 3 ? nil : (i * 3) & 15 }
d = Array.new(64, 0)
r << column(d, col, cmap, 3, 0, 7, 3.5, 0.75, 32, 8) << d.dup
r << column(d, col, cmap, 5, 1, 6, -300.25, 1.9, 32, 8) << d.sum
r << column(d, col, cmap, 5, 1, 6, 3, 2, 32, 8) << d.sum
r << column(d, col, cmap, 5, 1, 6, 3.5, 0.75, -7, 8) << d.sum
r << try { column(d, col, cmap, 5, 1, 6, 3.5, 0.75, 0, 8) }
r << try { column(d, col, cmap, 5, 1, 6, 3.5, 0.75, 2.5, 8) }
c2 = col.dup; c2[4] = false; c2[5] = 2**64; c2[6] = 1.0
r << try { column(d, c2, cmap, 5, 1, 6, 3.5, 0.75, 32, 8) } << d.sum
r << try { column([], col, cmap, 0, 4611686018427387901, 4611686018427387903, 3.5, 0.75, 32, 0) }

a = Array.new(20) { |i| i * 37 + 5 }
r << mix(a, 20, 0x55) << a.dup
a = Array.new(20) { |i| -(i * 37) - 5 }
r << mix(a, 20, -8) << a.dup
a[7] = 2**64
r << mix(a, 20, 3) << a.dup
a[7] = 1.5
r << try { mix(a, 20, 3) } << a[0, 9]
a[7] = 3
r << try { mix(a, 20, 2**70) } << try { mix(a, 30, 1) }

f = Array.new(10) { |i| i + 0.5 }
r << fsum(f, 10) << f.dup
f = Array.new(10) { |i| i }
r << fsum(f, 10) << f.dup
f = [1.5, 2, nil, 4.0]
r << try { fsum(f, 4) } << f
f = [1.5, 2.5].freeze
r << try { fsum(f, 2) } << f

g = [1, 2, 3, 4]
r << try { grow(g, 6, 2) }
r << g
r << grow([1, 2, 3], 3, 0.5) << grow([1.5, 2, 3.5], 3, 2) << grow([1, 2, 3], 3, 2**61) << grow([4611686018427387903, 1], 2, 1)
r << grow([1 << 40, 1 << 20, 7], 3, 1 << 40) << grow([-(1 << 61), 5], 2, 2) << grow([3, 4], 2, 1 << 33)

r << try { brk((0..120).to_a, 50) } << try { brk((0..120).to_a, 500) } << try { brk([1, 3, 2.5, 600], 100) }
r << trunc([1, 2.5, -3.5, 1 << 40], 4) << trunc([1e18, -1e18, 2.9e18], 3) << try { trunc([1.0, 1e25], 2)[1] > 10**24 } << try { trunc([1, nil], 2) }

# a Float local that is unboxed when the loop is entered, and one after it
def after(a, n, w)
  t = w * 0.5
  i = 0
  while i < n
    t = t + a[i] * w
    a[i] = t.to_i & 255
    i += 1
  end
  u = t / 4
  [t, u, i]
end
r << after([1, 2, 3, 4], 4, 1.25) << after([1.5, 2.5], 2, 3) << after([1, 2], 2, 2) << try { after([1, "x"], 2, 1.5) }
# in a block, with the Arrays captured
tot = 0
[2, 3].each do |w|
  i = 0
  while i < 10
    cmap[i] = (cmap[i] * w + i) & 1023
    tot += cmap[i]
    i += 1
  end
end
r << tot << cmap
r
