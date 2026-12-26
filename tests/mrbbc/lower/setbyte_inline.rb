# String#setbyte writes the String in place: indexes from both ends and past them, values cut to a byte, and the Strings and
# receivers that the in-place path must leave to the call: a literal's and a slice's shared bytes, a frozen String, a class of
# the program with a setbyte of its own, a cached answer about the bytes, and arguments that are no small Integers.
class Own
  def setbyte(i, v) = [:own, i, v]
end
class Str < String
  def setbyte(i, v) = [:str, bytesize, i, v]
end
def sb(s, i, v) = s.setbyte(i, v)
def err
  yield
rescue TypeError, NoMethodError, IndexError, FrozenError => e
  e.class
end
def lit = "literal"
s = "abcdef" + "g"
r = [sb(s, 0, 65), sb(s, -1, 0x142), sb(s, 3, -1 & 0xff), s.bytes]
a = lit
sb(a, 0, 76)
r << a << lit
long = "0123456789" * 40
part = long[5, 300]
sb(part, 0, 33)
sb(long, 6, 34)
r << part[0, 4] << long[4, 4]
copy = long.dup
sb(copy, 0, 90)
r << copy[0, 2] << long[0, 2]
t = "ascii text" + "."
r << t.ascii_only?
sb(t, 0, 200)
r << t.ascii_only?
sb(t, 0, 97)
r << t.ascii_only? << t
r << err { sb(s, 7, 1) } << err { sb(s, -8, 1) } << err { sb("", 0, 1) }
r << err { sb("frozen".freeze, 0, 1) } << err { sb(nil, 0, 1) } << err { sb([1], 0, 1) }
r << err { sb(s, nil, 1) } << err { sb(s, 0, "x") }
r << sb(Own.new, 1, 2)
u = Str.new("abc")
r << sb(u, 0, 66)
r << u.getbyte(0)
buf = "\0" * 9
9.times { |i| sb(buf, i, 300 + i) }
r << buf.bytes
r
