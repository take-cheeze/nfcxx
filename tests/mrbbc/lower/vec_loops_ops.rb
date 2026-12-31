# VEC_LOOPS: the Array's size as the bound, Integer's & | ^ and *, and reductions of & | ^, with items and factors that
# leave what the fast code takes (a Float, nil, a Bignum, a product past the small range) at several places.
def bits(a, b, c)
  i = 0
  while i < a.size
    c[i] = (a[i] & b[i]) | (a[i] ^ 5)
    i += 1
  end
  c
end

def folds(a)
  x = 0
  o = 0
  n = -1
  i = 0
  while i < a.length
    x ^= a[i]
    o |= a[i]
    n &= a[i]
    i += 1
  end
  [x, o, n]
end

def dot(a, b)
  s = 0
  i = 0
  while i < a.size
    s += a[i] * b[i]
    i += 1
  end
  s
end

def scale3(a, c, k)
  i = 0
  while a.size > i
    c[i] = a[i] * k + i
    i += 1
  end
  c
end

def grow(a)
  i = 0
  while i <= a.size
    a[i] = i
    i += 1
    break if i > 5000
  end
  a.size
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
  t = 0
  a.each { |v| t += v if v.is_a?(Integer) }
  [a.size, a[0], a[1], a[a.size / 2], a[-2], a[-1], t]
end

def err
  yield
rescue => e
  e.class
end

BIG = 4611686018427387903
out = []
n = 2500
a = mk(n, -1200)
b = mk(n, 7, 13)
out << brief(bits(a, b, mk(n))) << folds(a) << folds(b) << folds([]) << folds(mk(9)) << dot(a, b) << brief(scale3(a, mk(n), 3))
out << brief(scale3(a, mk(n), -70000)) << brief(scale3(a, mk(n), 2.5)) << brief(scale3(a, mk(n), BIG)) << err { scale3(a, mk(n), nil) }
out << brief(scale3(a, mk(n), 1 << 30)) << brief(scale3(a, mk(n), (1 << 30) - 1)) << brief(scale3(a, mk(n), -(1 << 30))) << brief(scale3(a, mk(n), -(1 << 30) - 1))
out << err { dot(a, mk(n - 1)) } << dot(a, mk(n + 5)) << brief(bits(a, mk(n + 5), mk(3)))
[0, 7, 600, 2499].each do |at|
  [1.5, BIG, -BIG - 1, 1 << 31, -(1 << 31), 1 << 40].each do |v|
    f = a.dup
    f[at] = v
    out << dot(f, b) << dot(b, f) << dot(f, f) << brief(scale3(f, mk(n), 3))
    # (Integer's & | ^ with a Float: mruby converts it, the runtime raises as CRuby does)
    out << folds(f) << brief(bits(f, b, mk(n))) unless v.is_a?(Float)
  end
  g = a.dup
  g[at] = BIG * 8
  out << folds(g) << dot(g, b) << dot(g, g) << brief(scale3(g, mk(n), 3))
  h = a.dup
  h[at] = nil
  c = mk(n)
  # (nil has & | ^ of its own: no error, and true or false in the result)
  out << err { dot(h, b) } << brief(bits(h, b, c)) << c[at]
end
out << grow(mk(100)) << grow([])
out
