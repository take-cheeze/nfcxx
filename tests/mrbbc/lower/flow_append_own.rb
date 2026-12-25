# flow_append.rb with the program's own String#+, String#split and Array#join: every sum and call is asked
class String
  alias plus +
  def +(o)
    $plus = [self, o]
    plus(o)
  end
  def split(s, n = 0)
    s << "."
    [s, n]
  end
end
class Array
  def join(*a) = "own"
end
def tern(x) = "[" + (x ? x : "n") + "]"
def lits(c) = "<" + (c ? "yes" : "no") + ">"
def left(c, x) = (c ? "a" : "b") + x + "!"
def app(s, c)
  s << (c ? "one" : "two")
  s << (c == 1 ? "x" : c ? c.to_s : "nil")
end
def interp(c, l) = "a#{c ? "b" : "c"}d#{l ? l.join("-") : "none"}e#{c ? nil : "z"}"
def sums(l) = "(" + (l ? l.join(",") : "") + ")"
2.times do
  p tern("q"), tern(nil), lits(1), lits(nil), left(1, "x"), left(nil, "y")
  p app(+"", 1), app(+"", nil), app(+"", :s), interp(1, %w[p q]), interp(nil, nil), interp(1, [1, [2, nil]])
  p sums(%w[a b]), sums([]), sums([1, :b]), sums(nil)
end
# other receivers
def plus(x, c) = x + (c ? "s" : "t")
def push(x, c) = x << (c ? "s" : "t")
class Vec
  def initialize = @got = []
  def +(o)
    @got << o
    self
  end
  def <<(o) = @got << (o << "!")
  attr_reader :got
end
v = Vec.new
p plus("a", 1), plus("a", nil), push([], 1), push([1], nil)
p plus(v, 1).got, push(v, nil), push(v, 1), push(v, nil)
def frz(s, c) = s << (c ? "s" : "t")
def bad(x)
  yield x
rescue TypeError, FrozenError => e
  p e.class
end
bad(5) { |x| plus(x, 1) }
bad("abc".freeze) { |x| frz(x, 1) }
# a value that something else holds is not appended to
def held(c, x)
  l = []
  s = "h"
  l << s
  t = s + (c ? x : "e") + "."
  l << t << s
end
p held(1, "x"), held(nil, "x")
def kept(c, l)
  tail = "tail"
  r = (c ? l[0] : "new") + tail + "+"
  [r, l]
end
p kept(1, ["old"]), kept(nil, ["old"])
def early(x)
  "e" + (x.nil? ? (return :none) : x) + "f"
end
p early("m"), early(nil)
def loop_sum(n)
  i = 0
  r = []
  while i < n
    r << "i" + (i.even? ? "e" : (i += 1; "o")) + i.to_s
    i += 1
  end
  r
end
p loop_sum(5)
def nest(a, b) = "1" + (a ? "2" + (b ? "3" : "4") + "5" : b ? "6" : "7") + "8"
p nest(1, 1), nest(1, nil), nest(nil, 1), nest(nil, nil)
def arrs(c, x) = [0] + (c ? x : [1]) + [2]
x = [9]
p arrs(1, x), arrs(nil, x), x
def andor(x) = "v" + (x || "dflt") + (x && "set" || "unset")
p andor("k"), andor(nil)
def resc(x)
  "r" + (begin
    Integer(x).to_s
  rescue ArgumentError
    "bad"
  end) + "s"
end
p resc("12"), resc("zz")
def esc(x) = x.start_with?("a", "b") ? x.split(",", 2) : x.split(";", -1)
2.times { p esc("a,b,c"), esc("b"), esc("c;d;"), esc("c") }
class Odd
  def start_with?(a, b) = (a << b).size > 9
  def split(s, n) = [s << "z", n]
end
2.times { p esc(Odd.new) }
p $plus
