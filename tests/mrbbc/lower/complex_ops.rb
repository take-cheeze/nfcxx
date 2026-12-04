# Complex: Kernel#Complex, Complex.rect and polar, + - * / with Integers, Floats and Complex values (either side), ==, <=>, abs, arg, conjugate, the parts, to_s and inspect, and Numeric's real/imag/arg; the .want is CRuby's (the pinned mruby has no Complex)
inf = 1.0 / 0
nan = 0.0 / 0
r = []
a = Complex(1, 2)
b = Complex(3.5, -4)
r << a << b << Complex(1) << Complex(1.5, 0) << Complex.rect(2, 3) << Complex.rectangular(1.5) << Complex(Complex(1, 2), 3) << Complex(1, Complex(1, 2))
r << a + b << a - b << a * b << b / a << a + 1 << 1 + a << a - 1.5 << 1.5 - a << a * 2 << 2.0 * a << a / 2.0 << 3 / Complex(1.0, 1)
r << Complex(2, 4) / 2 << Complex(5, 0) / Complex(1, 2) << Complex(1.0, 2) / Complex(3, 4) << Complex(1, 2) / Complex(0.5, 0.25)
r << 2 * Complex(inf, 0) << Complex(inf, 0) * Complex(0, 1) << Complex(0, inf) * Complex(2.0, 0) << Complex(1, nan) << Complex(1, -inf)
r << 1 - Complex(1, 0.0) << 2 + Complex(1, -0.0) << 0 + Complex(-0.0, 1) << Complex(-0.0, 1) + 0.0 << -Complex(1, 0.0) << Complex(1, 0.0).conjugate
r << (a == Complex(1, 2)) << (a == b) << (Complex(1, 0) == 1) << (1 == Complex(1, 0)) << (Complex(1.0, 0) == 1) << (a != 1) << (a == "x")
r << (Complex(1, 0) <=> 2) << (Complex(3, 0.0) <=> Complex(2, 0)) << (a <=> 1) << (1 <=> Complex(1, 0))
r << Complex(3, 4).abs << Complex(4, 0).abs << Complex(0, -3).abs << Complex(0.0, -3).abs << Complex(-3, 0.0).abs << Complex(1.0, 0).abs
r << a.arg << Complex(-1, 0).arg << Complex(-0.0, -0.0).arg << Complex(0, 1.5).angle << b.phase
r << a.real << a.imaginary << b.imag << a.conjugate << b.conj << a.abs2 << b.abs2 << a.rectangular << b.rect << Complex(3, 4).polar
r << a.real? << 1.real? << 3.real << 3.imag << 2.5.imaginary << 3.0.conjugate << -2.arg << 1.5.arg << -0.0.arg << 0.arg << nan.arg.nan? << 5.polar << -2.5.rect
r << a.to_s << b.inspect << Complex(1e20, 1e-5).to_s << Complex(-1, nan).to_s << Complex(1, -inf).to_s << Complex(1.0, -0.0).inspect << "#{a}"
r << Complex.polar(1, 0) << Complex.polar(1.0, 0) << Complex.polar(2, Math::PI) << Complex.polar(2, Math::PI / 2) << Complex.polar(0, 1.0)
r << Complex.polar(0.0, 1.0) << Complex.polar(1, 1) << Complex.polar(1.5, 2.0) << Complex.polar(3) << Complex.polar(1, -Math::PI / 2)
r << Complex.polar(1.5, -0.0) << Complex.polar(-0.0, 1.0) << Complex.polar(2, 3) << Complex.polar(0.5, Math::PI)
r << Complex.polar(2, 3 * Math::PI / 2) << Complex.polar(0.25, Math::PI / 2 * 3) << Complex.polar(1.0, -Math::PI) << Complex.polar(3, 2 * Math::PI)
r << a.class << a.is_a?(Numeric) << a.frozen? << -a << +a << a.zero? << Complex(0, 0.0).zero? << Complex(2, 0).to_i << Complex(2.5, 0).to_f
r << [a, b, Complex(1, 2)].uniq << { a => 1 }[Complex(1, 2)] << [a, 1].include?(Complex(1, 0))
r << (Complex(1, 2) < 1 rescue "no <")
z = Complex(0, 0)
[1, 2, 3].each { |k| z += Complex.polar(k, k * 0.5) }
r << z << z.real.round(10)
r
