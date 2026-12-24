# PIECE: a literal or an Integer#chr that is only appended (<<, an interpolation) or added (+) is not made as a String. Other
# receivers and operands go the ordinary way, and raise as they do there.
class Own
  def <<(o) = [:app, o]
  def +(o) = [:add, o]
  def chr = "own"
end
class Str < String
  def <<(o) = [:str, o]
end
def lit(o) = o << "lit"
def chr(o, i) = o << i.chr
def add(o) = o + "lit"
def interp(x) = "<#{x}|#{x}>"
def chain(o, i) = o << "a" << i.chr << "b" << (i + 1).chr
def build(n)
  s = +""
  i = 0
  while i < n
    s << (97 + i % 26).chr
    s << "," if i % 10 == 9
    i += 1
  end
  s
end
def esc(s)
  out = ""
  s.each_byte do |c|
    if c >= 97 && c <= 122
      out << c.chr
    else
      out << "_x" << (c < 16 ? "0" : "") << c.to_s(16)
    end
  end
  out
end
def err
  yield
rescue TypeError, RangeError, NoMethodError, RuntimeError => e
  e.class
end
r = []
r << lit(+"") << lit([1]) << lit(Own.new) << lit(Str.new("s")) << chr(+"x", 65) << chr([1], 65) << chr(Own.new, 65)
r << chr(Str.new("s"), 65) << chr(+"x", Own.new) << add("p") << add("") << add(Own.new)
r << interp(1) << interp(nil) << interp(:sym) << interp("s") << interp([1, "a"]) << chain(+"", 65) << build(100) << esc("ab-c d\n")
r << err { lit(nil) } << err { lit(5) } << err { chr(+"", 300) } << err { chr(+"", -1) } << err { chr(+"", nil) } << err { add(1) } << err { add(nil) }
r << err { lit("fr".dup.freeze) } << err { chr("fr".dup.freeze, 65) } << err { add([1]) }
# the receiver is the object that grows, and a sum is a new one
s = +"base"
t = lit(s)
u = add(s)
t << "!"
u << "?"
r << s << t.equal?(s) << u << chr(+"a", 200).size
# a slice shares its bytes until one of them changes
long = "abcdefgh" * 40
part = long[8, 200]
lit(part)
r << long.size << part.size << part[-5, 5] << long[200, 8]
# an answer that is ASCII only, then not
v = add("x")
v << "é"
r << (v + "é").size << [v, "é"].join("é").size << "é#{v}é".size
# a sum of a literal is never a Float, wherever its result goes: a return, a local, another sum, an instance variable
class Sums
  def initialize = @out = ["a", "b"]
  def ret = @out.join("-") + "z"
  def local(x)
    y = x + "lit"
    z = y + "t"
    y = 1.5 + z.size if z.size > 5
    [y, z]
  end
  def ivar(x)
    @s = x + "i"
    @f = x.size + 0.5
    [@s, @f]
  end
  def chain(x, y) = x + "," + y + ";"
  def loop(n)
    s = "" + "s"
    f = 0.0
    n.times { |i| f = f + i * 0.5; s = s + "+" }
    [s, f]
  end
end
e = Sums.new
r << e.ret << e.local("q") << e.local("quux") << e.ivar("v") << e.chain("a", "b") << e.loop(4) << ["c", "d"].join("|") + "e"
r
