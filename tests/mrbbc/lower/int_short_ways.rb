# The runtime's short ways on small Integers: `[a, b].min` and `.max` of a literal pair (mrbbc_vals_minmax), clamp(lo, hi)
# (core_clamp) and the step of a Range's each, upto and each_index (mrbbc_it_next). Each is tried with the values that
# must take the long way too: equal values, a Float or a Bignum among them, bounds out of order, an empty and a
# one-element Range, and a Range that ends at the largest small Integer.
def mn(a, b)
  [a, b].min
end

def mx(a, b)
  [a, b].max
end

def cl(v, lo, hi)
  v.clamp(lo, hi)
end

def rng(a, b)
  out = []
  (a..b).each { |i| out << i }
  out
end

big = 4611686018427387904
r = []
r << mn(1, 2) << mn(2, 1) << mn(-3, -3) << mn(-5, 4) << mn(1, 0.5) << mn(1.0, 1) << mn(big, 1) << mn(-big, big)
r << mx(1, 2) << mx(2, 1) << mx(-3, -3) << mx(-5, 4) << mx(1, 1.5) << mx(1, 1.0) << mx(big, 1) << mx(big - 1, big - 2)
r << cl(5, 0, 3) << cl(-5, 0, 3) << cl(2, 0, 3) << cl(3, 3, 3) << cl(2.5, 0, 2) << cl(7, 0, 2.5) << cl(big, 0, 9) << cl(4, -big, big)
begin
  cl(1, 3, 0)
rescue ArgumentError => e
  r << e.class
end
r << rng(1, 4) << rng(3, 3) << rng(4, 3) << rng(-2, 1) << rng(big - 3, big - 1) << rng(big - 2, big + 1).size
a = []
3.upto(6) { |i| a << i }
[:x, :y, :z].each_index { |i| a << i }
(1..3).each { |i| (i..3).each { |j| a << i * 10 + j } }
r << a
r
