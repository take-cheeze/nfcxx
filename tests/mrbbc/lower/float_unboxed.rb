# Unboxed Float temporaries: a + - * / whose result only the next operator reads keeps it as a double
class V
  attr_reader :v
  def initialize(v) = @v = v
  def +(o) = V.new(@v + (o.is_a?(V) ? o.v : o))
  def coerce(o) = [V.new(o), self]
end
def poly(x, y) = x * x - y * y + 2.5 * x / y
def mixed(a, b, c) = a * b + c * c
def cmp(a, b) = a * a + b * b < 4.0
r = []
r << poly(1.5, 0.5) << poly(3, 2) << poly(1.5, 2) << poly(2, 0.5)
r << mixed(1.5, 2, 0.25) << mixed(2, 3, 4) << mixed(0.5, 0.5, 1) << mixed(2, 3, 1.5)
r << cmp(1.0, 1.0) << cmp(2.0, 0.5) << cmp(1, 1) << cmp(0.5, 1)
r << (mixed(1.5, 2, 0.25) * 4).to_i
r << (1.0 * 2.0 / 0.0) << (-1.0 * 2.0 / 0) << (2.0 * 3.0 - 6.0)
s = 0.0
i = 0
while i < 100
  s = s + i * 0.5 * 2.0 - 0.25 * 4
  i += 1
end
r << s
w = V.new(1)
r << (2.0 * 1.5 + w.v) << (w + 1.5 * 2.0).v
begin
  r << 1.5 * 2.0 + nil
rescue TypeError => e
  r << e.class
end
begin
  r << 1.5 * 2.0 + "x"
rescue TypeError => e
  r << e.class
end
begin
  r << (2.0 * 3.0 < nil)
rescue ArgumentError => e
  r << e.class
end
x = 3.0
y = 2.0 * x + 1
r << y << (2 * x) << (x * 2 + 1) << ((x / 2) * 2 == x)
r
