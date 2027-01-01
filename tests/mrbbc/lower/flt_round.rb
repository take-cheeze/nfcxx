# FLT_ROUND: abs, ceil and floor of an operator's Float result are answered in the lowered code (abs stays unboxed for a
# reader that takes it so); -0.0, NaN, the infinities, values past the small Integers and receivers that are not Floats
# take the answer the send gives.
def a(x, y) = (x * y).abs
def c(x, y) = (x * y).ceil
def f(x, y) = (x * y).floor
def chain(x, y) = (x - y).abs * 2.0 + (x * y).floor - (x / y).ceil
def kept(x, y)
  d = (x - y).abs
  [d, d.class, d.equal?(d)]
end
def mixed(x, y) = [(x * y).abs, (x * y).ceil, (x * y).floor]
def err(x, y)
  yield x, y
rescue FloatDomainError => e
  [e.class, e.message]
rescue NoMethodError => e
  e.class
end
out = []
[0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 2.0, -2.0, 1234567.25, -1234567.25, 3.9e18, -3.9e18].each { |v| out << mixed(v, 1.0) }
out << [a(4.0e18, 1.0), c(4.0e18, 1.0), f(-4.0e18, 1.0), c(1e19, 1.0), f(-1e19, 1.0)]
out << [a(-Float::INFINITY, 1.0), a(Float::NAN, 1.0).nan?]
out << [err(Float::NAN, 1.0) { |x, y| c(x, y) }, err(Float::INFINITY, 1.0) { |x, y| f(x, y) }, err(-Float::INFINITY, 1.0) { |x, y| c(x, y) }]
out << [mixed(3, -4), mixed(-7, 3), mixed(3, 0.5), a(1 << 40, 1 << 40), err("ab", 2) { |x, y| a(x, y) }]
out << [chain(5.5, 2.0), chain(-1.0, 3.0), chain(10, 4), kept(1.5, 4.0), kept(3, 9)]
t = 0.0
i = 0
while i < 60
  t += (i * 0.37 - 11.0).abs + (i * 0.21 - 6.0).floor + (i * -0.43).ceil
  i += 1
end
out << t
out
