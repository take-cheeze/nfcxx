# Tests a loop's unboxed body makes once (mrb_lower_plans.hpp's vk_hoist_plan, VER_HOIST): a loop that starts `i <= n` or
# `i < n` and ends `i += step` gets a second unboxed body that does not test an index made of the counter, of registers
# the loop does not write and of constants, entered when the first and the last value of each index are inside its Array
# and every such register is within 32 bits. Each case below breaks one of those: an Array that is too short, that is
# frozen, that grows, shrinks or is replaced while the loop runs (through another name for it), a bound or an offset that
# no 32 bits hold, items of other kinds, a Float no Integer holds.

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

# an index that is the counter less a register, a strict bound, a step of 3
def back(dst, src, base, n)
  i = base
  s = 0
  while i < n
    v = src[i - base]
    dst[i] = v + 1
    s += v
    i += 3
  end
  [i, s]
end

# the counter less a register, read only
def rd(src, base, n)
  i = base
  s = 0
  while i < n
    s += src[i - base]
    i += 1
  end
  [i, s]
end

# the Array read is the Array written, one item ahead: the store never grows it while the index is inside
def shift(a, n, k)
  i = 0
  while i < n
    a[i] = a[i + k]
    i += 1
  end
  a
end

# a constant index and one that is a register the loop does not write
def fixed(a, b, k, n)
  i = 0
  s = 0
  while i < n
    s += a[3] + b[k]
    b[k] = s & 255
    i += 1
  end
  s
end

# a product of the counter: 5 * i + 2
def scaled(a, n)
  i = 0
  s = 0
  while i <= n
    s += a[i * 5 + 2]
    i += 1
  end
  s
end

# Floats stored (an Array that keeps them unboxed, or boxes) and a Float that joins an Integer in one register
def fmix(a, o, n, f)
  i = 0
  t = 0
  while i < n
    v = a[i] * f
    t = v if i & 1 == 0
    o[i] = v
    i += 1
  end
  [t, o]
end

# a `next` and a `break`: the step is not the loop's last instruction on every way, so the counter's shape is not taken
def skip(a, n)
  i = 0
  s = 0
  while i < n
    v = a[i]
    i += 1
    next if v & 1 == 0
    break if v > 90
    s += v
  end
  [i, s]
end

# the bound is written in the loop
def moving(a, n)
  i = 0
  s = 0
  while i < n
    s += a[i]
    n -= 1 if s > 20
    i += 1
  end
  [i, n, s]
end

def cs(a)
  t = 0
  a.each { |v| t += v.is_a?(Integer) ? v : v.is_a?(Float) ? (v * 4).to_i : 5 }
  t + a.size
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
# the tables are too short for the bound, the destination for the offset; a bound below the start
d = Array.new(40, 0)
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 4, 16, 8) } << cs(d)
r << try { span(d, src, cmap, xs, ys[0, 9], 3.5, 10.25, -4.5, 0, 15, 8) } << cs(d)
d = Array.new(12, 0)
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << d
d = Array.new(40, 0)
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 9, 3, 8) << cs(d)
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, -4, 3, 8) << d
r << span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 2, 9, -12) << d
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 2, 9, -30) } << cs(d)
# the texture is shorter than the largest index the masks allow; the colormap shorter than a texel
r << try { span(d, src[0, 40], cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) } << cs(d)
r << try { span(d, src, cmap[0, 9], xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) } << cs(d)
# bounds, starts and offsets that 32 bits do not hold, and ones a small integer does not
big = Array.new(8, 1)
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 2**40, 8) } << cs(d)
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 2**33, 2**33 + 2, 8) }
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 3, -(2**35)) }
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 2**62 - 2, 2**62 - 1, 8) }
r << try { span(d, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 2**64, 8) }
r << rd(big, 2**31 - 4, 2**31 + 3) << rd(big, 2**40, 2**40 + 5) << rd(big, 2**62 - 3, 2**62 - 1) << rd(big, -(2**33), 4 - 2**33)
r << try { rd(big, 2**31 - 4, 2**31 + 9) } << try { rd(big, -(2**40), 3) }
# a frozen destination; a destination that is the Array read
r << try { span(d.dup.freeze, src, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 3, 8) }
m = Array.new(64) { |i| i & 15 }
r << span(m, m, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) << m
m = Array.new(64) { |i| i & 15 }
r << span(m, src, m, xs, ys, 3.5, 10.25, -4.5, 0, 15, 2) << m
# items of other kinds: an Integer and nil in a Float table, a Float and a String among the texels, a big Integer
m = xs.dup; m[5] = 2; d = Array.new(40, 0)
r << span(d, src, cmap, m, ys, 3.5, 10.25, -4.5, 0, 15, 8) << cs(d)
m = xs.dup; m[7] = nil
r << try { span(d, src, cmap, m, ys, 3.5, 10.25, -4.5, 0, 15, 8) } << cs(d)
m = src.dup; m[3] = "s"; m[4] = 2.0; m[5] = nil; m[6] = 2**70
r << try { span(d, m, cmap, xs, ys, 3.5, 10.25, -4.5, 0, 15, 8) } << cs(d)
# Floats no Integer holds
r << try { span(d, src, cmap, xs, ys, 1e30, 10.25, -4.5, 0, 3, 8) } << cs(d)
r << try { span(d, src, cmap, xs, ys, 1.0 / 0, 10.25, -4.5, 0, 3, 8) }
r << try { span(d, src, cmap, xs, ys, 0.0 / 0, 10.25, -4.5, 0, 3, 8) }
# the column: an index of 6 * y + x
col = Array.new(32) { |i| i % 5 == 0 ? nil : i & 15 }
d = Array.new(60, 0)
r << column(d, col, cmap, 3, 0, 9, 0.5, 1.75, 32, 6) << d.dup
r << column(d, col, cmap, 5, 2, 9, 0.5, 1.75, 32, 6) << d.dup
r << column(d, col, cmap, 6, 2, 9, 0.5, 1.75, 32, 6) << d.size
r << try { column(d, col, cmap, -20, 0, 9, 0.5, 1.75, 32, 6) } << d.size
r << try { column(d, col, cmap, 3, 0, 9, 0.5, 1.75, 0, 6) }
r << try { column(d, col, cmap, 3, 0, 9, 0.5, 1.75, 32, -(2**40)) } << d.size
r << try { column(d, col, cmap, 3, 0, 9, 0.5, 1.75, 32, 2.5) }
r << column(d, col, cmap, 3, 0, 9, 0.5, 1.75, -7, 6) << cs(d)
# the counter less a register, by threes
d = Array.new(20, 0)
r << back(d, src, 5, 20) << d.dup
r << back(d, src, 5, 23) << d.size
r << try { back(d, src[0, 4], 5, 20) }
r << back(d, src, 30, 20) << back(d, src, -3, 6)
# the Array read is the one written; it grows where the index passes its end, and the loop goes on
a = Array.new(10) { |i| i }
r << shift(a, 9, 1).dup << shift(a, 10, 1).dup << shift(a, 12, -2).dup << a.size
a = Array.new(6) { |i| i * 1.5 }
r << shift(a, 5, 1).dup
# a constant index, and a register's
a = [4, 5, 6, 7]; b = [1, 2, 3]
r << fixed(a, b, 1, 5) << b.dup << fixed(a, b, -1, 3) << b.dup
r << try { fixed(a, b, 3, 2) } << try { fixed([1, 2], b, 0, 2) } << try { fixed(a, b.dup.freeze, 0, 2) }
r << try { fixed(a, b, 2**40, 2) } << fixed(a, b, 0, 0) << fixed(a, b, 0, -5)
# a product of the counter
a = Array.new(40) { |i| i * 3 }
r << scaled(a, 7) << try { scaled(a, 8) } << scaled(a, -1) << try { scaled(a, 2**45) }
# Floats: into an Array of a literal (it keeps them unboxed), into one the runtime made, with an Integer
o = [0.0, 0.0, 0.0, 0.0, 0.0, 0.0]
r << fmix([1.5, 2.5, 3.5, 4.5, 5.5, 6.5], o, 6, 0.5) << cs(o)
o = Array.new(6, 0)
r << fmix([1.5, 2, 3.5, 4, 5.5, 6.5], o, 6, 2) << o
r << try { fmix([1.5, 2.5, nil], o, 3, 0.5) } << fmix([1.5, 2.5], o.dup.freeze, 0, 0.5)[0]
r << try { fmix([1.5, 2.5], o.dup.freeze, 2, 0.5) }
r << skip(Array.new(30) { |i| i * 5 }, 30) << try { skip([1, 3, nil], 3) }
r << moving(Array.new(30) { |i| i }, 30) << try { moving([1, 2], 30) }
# many runs, so a body that kept something of an earlier Array would show
t = 0
40.times do |k|
  d = Array.new(24 + (k & 7), 0)
  x = try { span(d, src, cmap, xs, ys, 3.5 + k, 10.25, -4.5, k & 3, 15, k & 15) }
  t = (t * 31 + (x.is_a?(Integer) ? x : 7) + cs(d)) & 0xffffff
end
r << t
p r
