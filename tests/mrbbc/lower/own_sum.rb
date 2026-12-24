# OWN_SUM: a sum whose left operand is a String that nothing else holds (a literal, an interpolation, another such sum) appends
# to it. No String that the program can see may change, and other operands raise as they do elsewhere.
class Str < String
end
class Num
  def initialize(n) = @n = n
  def +(o) = @n + o
end
def par(x) = "(" + x + ")"
def three(a, b) = "<" + a + "," + b + ">"
def inter(a, b) = "#{a}:" + b + "#{a}" + b
def left(x) = x + "a" + x + "b"
def nest(x)
  x.is_a?(Array) ? "(" + x.map { |y| nest(y) }.join(" ") + ")" : x.to_s
end
def pick(a, c) = "[" + (c ? a : "none") + "]"
def keep(a)
  s = "k" + a
  t = s + "1"
  u = s + a
  s << "!"
  [s, t, u]
end
def flt(n, f) = [n + f + 0.5, 1.5 + f + n]
def twice(a) = 2.times.map { |i| "i" + a + i.to_s }
def loop_sum(n)
  s = ""
  n.times { |i| s = "x" + s + i.to_s }
  s
end
def self_arg(s) = "a" + s + s + s.upcase + (s << "z")
def err
  yield
rescue TypeError, NoMethodError => e
  e.class
end
q = "q"
r = [par("a"), par(q), par(""), three(q, "é").bytes, three("é", q).bytes, inter(1, q), inter(nil, "é").bytes, left("l"), q]
r << nest([1, [2, "x", []], :y]) << pick(q, true) << pick(q, false) << keep("w") << flt(2, 0.25) << twice("t") << loop_sum(12)
r << par(Str.new("sub")) << par(Str.new("sub")).class << self_arg("s".dup) << par("f".freeze) << par("x" * 100).size
r << err { par(1) } << err { par(nil) } << err { par(1.5) } << err { par([1]) } << err { three("a", :b) } << Num.new(3) + 4
big = "abcdefgh" * 40
part = big[8, 200]
r << par(part).size << part.size << big.size << part[0, 8]
# the literal of each call is a new one
r << [par("1"), par("2")] << "é".size + par("é").size
r
