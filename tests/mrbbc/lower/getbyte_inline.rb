# String#getbyte and bytesize read the String in place: every index in range and out of it, bytes of 128 and more, slices, long and
# changed Strings, subclasses, and receivers and arguments that are something else.
class Str < String
end
class Own
  def getbyte(i) = [:own, i]
  def bytesize = :size
end
def gb(s, i) = s.getbyte(i)
def bs(s) = s.bytesize
def err
  yield
rescue TypeError, NoMethodError, ArgumentError => e
  e.class
end
def scan(s)
  i = 0
  sum = 0
  while i < s.bytesize
    c = s.getbyte(i)
    sum += c if c >= 97
    i += 1
  end
  sum
end
s = "abc"
r = [(-5..4).map { |i| gb(s, i) }, gb("", 0), gb("", -1), gb("é", 0), gb("é", -1), bs("é"), bs(""), scan("a b\xff z")]
long = "0123456789" * 50
part = long[7, 300]
r << gb(part, 0) << gb(part, 299) << gb(part, 300) << bs(part) << gb(long, 499) << scan(long + "a")
s << "\u{ff}"
r << bs(s) << gb(s, 3) << gb(s.freeze, 0) << gb("lit", 1) << gb(Str.new("sub"), 2) << bs(Str.new("sub"))
r << gb(Own.new, 3) << bs(Own.new) << err { gb(nil, 0) } << err { gb([1], 0) } << err { bs(5) } << err { bs(nil) }
r << err { gb("a", nil) } << err { gb("a", "b") } << (gb("a", 2**40)).nil?
r
