# The short ways of `[a, b].min`/`.max` and `clamp(lo, hi)` for Floats (mrbbc_vals_minmax, core_clamp) give what the
# general code gives: the same object of two equal ones, the errors of a NaN and of bounds out of order.
def mm(a, b) = [[a, b].min, [a, b].max]
def cl(x, lo, hi) = x.clamp(lo, hi)
def err
  yield
rescue ArgumentError => e
  e.class
end
nan = 0.0 / 0.0
inf = 1.0 / 0.0
p mm(1.5, 2.5), mm(2.5, 1.5), mm(1.5, 1.5), mm(1, 1.5), mm(1.5, 1), mm(2, 1.5), mm(1.0, 1), mm(1, 1.0)
p mm(-0.0, 0.0), mm(0.0, -0.0), mm(inf, 1.0), mm(-inf, 1), mm(4611686018427387904, 1.5), mm(1.5, 4611686018427387904)
p err { mm(nan, 1.0) }, err { mm(1.0, nan) }, err { mm(1, nan) }
p cl(0.5, 0.0, 1.0), cl(-0.5, 0.0, 1.0), cl(1.5, 0.0, 1.0), cl(0.0, 0.0, 1.0), cl(1.0, 0.0, 1.0), cl(-0.0, 0.0, 1.0)
p cl(inf, 0.0, 1.0), cl(-inf, 0.0, 1.0), cl(0.5, 0.5, 0.5), cl(0.5, -inf, inf)
p cl(0.5, 0, 1), cl(2, 0.0, 1.0), cl(2.5, 0, 1.0), cl(-1, 0.5, 1)
p err { cl(0.5, 1.0, 0.0) }, err { cl(nan, 0.0, 1.0) }, err { cl(0.5, nan, 1.0) }, err { cl(0.5, 0.0, nan) }
a = 1.5
b = 1.5
p [a, b].min.equal?(a), [a, b].max.equal?(a), a.clamp(0.0, 2.0).equal?(a)
