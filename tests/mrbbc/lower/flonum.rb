# FLONUM (the 8-byte layout): the Floats of an exponent of -127 .. 128 are words with no object, the rest (0.0, -0.0, NaN,
# the infinities, subnormals, huge and tiny ones) are boxes. Both kinds meet every path here: operators, arguments and
# results, instance variables, Array items, Hash keys, blocks, case/when and the Symbols, whose word changed with it.
class Acc
  def initialize(x)
    @x = x
    @sum = 0.5
  end
  def add(y)
    @sum += y
    @x * 2.0 + y
  end
  attr_reader :x, :sum
end

def kind(v)
  case v
  when :a then 1
  when Symbol then 2
  when Float then 3
  when Integer then 4
  else 5
  end
end

def twice(x) = x * 2.0 / 2.0

vals = [0.0, -0.0, 1.0, -1.0, 0.1, -0.1, 3.5, 1.0e38, -1.0e38, 1.5e300, -1.5e300, 1.0e-38, 1.0e-300,
        5.0e-324, 2.0**127, 2.0**128, 2.0**129, -(2.0**128), -(2.0**129), 2.0**-126, 2.0**-127, 2.0**-128, -(2.0**-127),
        3.4028236692093846e38, 6.805647338418769e38, 1.7976931348623157e308, 2.2250738585072014e-308,
        1.0 / 0.0, -1.0 / 0.0]
out = []
vals.each do |x|
  o = Acc.new(x)
  s = 0.25
  s += x
  y = twice(x)
  out << [x, y, x == y, x.equal?(x), x.frozen?, x.eql?(x * 1.0), x.hash == (x * 1.0).hash, o.add(x), o.x, o.sum, s,
          -x, x.abs, x < 1.0, x > -1.0, x <=> 0.0, kind(x), x.is_a?(Float), x.class, x.to_s, x.dup, [x, x].uniq.size]
end
nan = 0.0 / 0.0
out << [nan.nan?, nan.to_s, kind(nan), (nan + 1.0).nan?]
h = {}
vals.each_with_index { |x, i| h[x] = i }
out << h.size << h.keys.map { |k| h[k] } << h[0.0] << h[-0.0] << h[2.0**128] << h[1.5]
out << vals.sort.map(&:to_s) << vals.max << vals.min << vals.sum.nan?
out << [1.5.object_id == (3.0 / 2.0).object_id, 2.5.object_id > 0]
out << [0.0 == -0.0, 1.5.equal?(1.5), (3.0 / 2.0).equal?(1.5), 1.5 == 1, 1.0 == 1, 1.0.eql?(1), :a == 1.0, 1.0 == :a]
syms = [:a, :b, :count, 1.5, 2, "s"]
out << syms.map { |s| kind(s) } << syms.map { |s| s.is_a?(Symbol) } << syms.map { |s| s == :a } << syms.map { |s| s.inspect }
m = { a: 1.5, b: -2.25 }
m[:c] = m[:a] + m[:b]
out << m << m.keys << m[:c]
$g = 0.0
acc = [1.5, 2.5, 1.0e300].map { |v| $g += v; v * v }
out << acc << $g
z = Array.new(4, 0.5)
4.times { |i| z[i] += i * 0.25 }
out << z
out
