# VEC_LOOPS over the bytes of Strings (getbyte, setbyte and bytesize at the counter), on Strings that break what the chunks
# assume: frozen, a literal's static bytes, a subclass with its own getbyte, a short one, the same String on both sides,
# values that are not bytes or not Integers, and an Array or nil in the String's place.
def bsum(s)
  t = 0
  i = 0
  while i < s.bytesize
    t += s.getbyte(i)
    i += 1
  end
  t
end

def bxor(s, n)
  x = 0
  i = 0
  while i < n
    x ^= s.getbyte(i) * 3
    i += 1
  end
  x
end

def bcopy(d, s, n)
  i = 0
  while i < n
    d.setbyte(i, s.getbyte(i))
    i += 1
  end
  d
end

def badd(d, s, k)
  i = 0
  while i < s.bytesize
    d.setbyte(i, s.getbyte(i) + k)
    i += 1
  end
  d
end

def unpack(a, s)
  i = 0
  while i < s.bytesize
    a[i] = s.getbyte(i) | 256
    i += 1
  end
  a
end

def pack(d, a, n)
  i = 0
  while i < n
    d.setbyte(i, a[i])
    i += 1
  end
  d
end

def mix(d, s, a)
  i = 0
  while i < a.size
    d.setbyte(i, (s.getbyte(i) ^ a[i]) & 127)
    i += 1
  end
  d
end

# sums of 32 bits with terms below zero
def folds(s, d)
  t = 0
  x = -1
  o = 0
  i = 0
  while i < s.bytesize
    t += s.getbyte(i) - 300
    t -= d.getbyte(i) * 5
    x &= s.getbyte(i) | 64
    o |= d.getbyte(i) - 200
    i += 1
  end
  [t, x, o]
end

class Loud < String
  def getbyte(i)
    super + 1
  end
end

def err
  yield
rescue StandardError => e
  e.class
end

def mk(n)
  s = String.new
  i = 0
  while i < n
    s << ((i * 7 + 3) % 95 + 32).chr
    i += 1
  end
  s
end

def nums(n, k)
  a = []
  i = 0
  while i < n
    a << (i * 37 + k) % 251
    i += 1
  end
  a
end

def head(s)
  [s.bytesize, s.getbyte(0), s.getbyte(1), s.getbyte(s.bytesize / 2), s.getbyte(-2), s.getbyte(-1), bsum(s)]
end

out = []
[0, 1, 7, 8, 9, 511, 512, 513, 1300].each do |n|
  s = mk(n)
  a = nums(n, 5)
  out << bsum(s) << bxor(s, n) << head(bcopy(mk(n).reverse, s, n)) << head(badd(mk(n), s, 200)) << head(badd(mk(n), s, -300))
  out << unpack([0] * n, s).sum << head(pack(mk(n), a, n)) << head(mix(mk(n), s, a))
  out << head(bcopy(s, s, n)) << head(badd(s.dup, s, 1)) if n > 0
end
n = 1300
s = mk(n)
# a count past the String: nil from getbyte, IndexError from setbyte
out << err { bxor(s, n + 3) } << err { bcopy(mk(n - 2), s, n) } << err { bcopy(mk(n), mk(n - 2), n) }
# frozen, and a literal
fz = mk(n).freeze
out << err { bcopy(fz, s, n) } << head(fz) << bsum(fz) << err { badd(fz, s, 1) }
lit = "0123456789abcdefghijklmnopqrstuvwxyz"
out << bsum(lit) << head(badd(lit.dup, lit, 1)) << head(lit)
# a subclass with a getbyte of its own, and one without
ld = Loud.new(mk(n))
out << bsum(ld) << bxor(ld, n) << head(bcopy(mk(n), ld, n))
# values that are not small integers, at the first, a middle and the last index and at a chunk's edge
[0, 1, 511, 512, 700, n - 2, n - 1].each do |at|
  [4611686018427387903, -4611686018427387904, 1 << 70, 2.5, nil, "x", 1000, -1].each do |v|
    a = nums(n, 9)
    a[at] = v
    d = mk(n)
    out << err { pack(d, a, n).bytesize } << head(d) << d.getbyte(at)
    next unless v.is_a?(Integer)  # (Integer#^ with nil or a String: mruby answers, the runtime raises as CRuby does)
    d = mk(n)
    out << err { mix(d, s, a).bytesize } << head(d)
  end
end
# an Array, nil, an Integer and a Symbol in the String's place
[[1, 2, 3, 4, 5, 6, 7, 8, 9, 10], nil, 12345, :abcdefghijkl].each do |x|
  out << err { bsum(x) } << err { bxor(x, 10) } << err { bcopy(mk(20), x, 10) } << err { bcopy(x, mk(20), 10) }
end
out << folds(s, s.reverse) << folds(s, fz) << folds("\x00\xff" * 700, s) << err { folds(s, mk(n - 1)) }
# multibyte text, and a String that grows while another loop reads it
u = "\u3042\u3044\u3046" * 100
out << bsum(u) << head(badd(u.dup, u, 1)).size
g = mk(600)
out << bsum(g)
g << mk(700)
out << bsum(g) << bxor(g, 1300)
out
