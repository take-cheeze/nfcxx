# Wider Float returns (flt_ret_wide and FretFold in mrb_lower.cpp): a method whose branches each end in an operator's result
# (an if/else, a ternary, a case) gives each path's double to a caller that asks; so does a method that returns another's
# value, a local such a call's value is moved into, and a return after a begin/rescue. Every path that has no double (an
# Integer, a String, a literal, a redefined method, method_missing, send) still gives a value.
def pick(x, y)
  if x > y
    x * 2.0 + y
  else
    y * 2.0 + x
  end
end
def tern(x) = x > 1 ? x * 0.5 : x - 3.25
def mixed(x)
  if x.is_a?(String)
    x + "!"
  elsif x > 2
    x * 3
  else
    x * 1.5
  end
end
def lit(x) = x > 0 ? x * 2.0 : 0.0
def kase(k, v)
  case k
  when :a then v + 1.0
  when :b then v * 2.0
  else v - 1
  end
end
def fwd(x) = pick(x, 1.0)
def fwd2(x) = fwd(x)
def via_local(x)
  r = tern(x)
  r
end
def odd_even(n) = n <= 0 ? 0.5 : even_odd(n - 1) * 1.0
def even_odd(n) = n <= 0 ? 0.25 : odd_even(n - 1)
def rescued(x)
  y = begin
    Integer(x)
  rescue ArgumentError
    -1
  end
  y * 0.5
end
def rescued2(a, b)
  q = a / b
  q * 1.0
rescue ZeroDivisionError
  -1.0
end
class Vec
  def initialize(x, y)
    @x = x
    @y = y
  end
  def len2 = @x * @x + @y * @y
  def norm = len2 > 0 ? len2 * 0.5 : 0.0
  def method_missing(name, *a) = name == :ghost ? 7.5 : super
end

out = []
s = 0.0
[0.0, 0.5, 1.5, 3.0, -2.0].each do |v|
  s += pick(v, 1.0) + tern(v) + lit(v) + kase(:a, v) + kase(:b, v) + kase(:c, v)
  s += fwd(v) + fwd2(v) + via_local(v)
  t = pick(v, 0.25)
  u = mixed(v) * 2
  out << [t, u, mixed(v), tern(v) < 0.5, [pick(v, v), lit(v)]]
end
out << s
out << [mixed(1), mixed(5), mixed(1) + 1.0, mixed(5) + 1.0, mixed("s"), tern(4) + 0.5, tern(1) + 0.5]
out << [odd_even(5) + 0.0, even_odd(4) + 0.0, odd_even(0) * 2.0]
out << [rescued("4") + 1.0, rescued("x") + 1.0, rescued2(3.0, 2) + 0.0, rescued2(3, 0) + 0.0, rescued2(3.0, 0) + 0.0]
v = Vec.new(3.0, 4.0)
out << [v.norm + 1.0, Vec.new(0, 0).norm + 1.0, v.ghost + 1.0, v.len2 * 1.0]
# a value read twice
a = pick(2.0, 1.0)
b = a
out << [a == b, a == pick(2.0, 1.0), pick(2.0, 1.0).to_s, pick(2, 1) + 0.0]
# redefined at run time: the callers ask, and the new bodies give values
def pick(x, y) = x > y ? "big" : 4
def tern(x) = x
out << [pick(3, 1) * 2, pick(1, 3) + 0.5, fwd(5) * 2, via_local(2.5) + 1.0, tern(1.5) + 0.25]
def via_send = [__send__(:lit, 2.0) + 1.0, __send__(:kase, :b, 1.5) * 2.0]
out << via_send
out
