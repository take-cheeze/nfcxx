# Kernel#Rational, Rational arithmetic, comparisons, conversions, and Numeric#to_r / numerator / denominator

a = Rational(2, 4)
b = Rational(-3, 6)
c = Rational("0.25")
d = Rational("3/4")
e = 0.5.to_r
f = 5.to_r
g = nil.to_r

z = begin
  Rational(1, 0)
  :no_err
rescue ZeroDivisionError
  :zde
end

[
  a.numerator, a.denominator, a.to_s, a.inspect,
  b.numerator, b.denominator, b.abs.to_s, (-b).to_s,
  c.to_s, d.to_s, e.to_s, f.to_s, g.to_s,
  (a + d).to_s, (d - a).to_s, (a * d).to_s, (d / a).to_s,
  (a + 1).to_s, (1 + a).to_s, (a + 0.5),
  a == Rational(1, 2), a == 0.5, 0.5 == a, f == 5, 5 == f,
  a <=> d, d <=> a, a <=> 0.5, a < d, d > a,
  d.to_i, Rational(-7, 2).to_i, a.to_f,
  a.zero?, g.zero?, a.positive?, b.negative?, a.real?, a.real.to_s, a.imag,
  5.numerator, 5.denominator, 0.25.numerator, 0.25.denominator,
  { Rational(1, 2) => :half }[Rational(2, 4)],
  z
]
