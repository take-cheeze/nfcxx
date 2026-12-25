# frozen_string_literal: true
# CHR_SET, and CHR_EQ and CHR_LOCAL with the byte read in place: include? of a constant that is always one frozen literal.
WS = " \t\n\v\x7f\xff"
EMPTY = ""
TWICE = "ab"
TWICE = "ab"
module Deep
  SET = "xyz("
  def self.in?(s, i) = SET.include?(s[i])
  class In
    def in?(s, i) = SET.include?(s[i])
  end
end
def ws(s, i) = WS.include?(s[i])
def none(s, i) = EMPTY.include?(s[i])
def twice(s, i) = TWICE.include?(s[i])
def skip(s, i)
  i += 1 while i < s.size && WS.include?(s[i])
  c = s[i]
  return [i, :end] if c.nil?
  [i, WS.include?(c), c == "a", c]
end
s = "a \tb\n\v\x7f\xffz\x00("
p((-11..10).map { |i| ws(s, i) })
p none("a", 0), twice("cab", 0), twice("cab", 1), twice("cab", 2), twice("cab", -1), twice("cab", -3)
p Deep.in?("a(z", 0), Deep.in?("a(z", 1), Deep::In.new.in?("a(z", 2), Deep::In.new.in?(["xy", "z"], 0)
p skip("  \t ab", 0), skip("   ", 0), skip("x", 0), skip("", 0)
def raises(s, i)
  ws(s, i)
rescue TypeError, NoMethodError => e
  e.class
end
p raises("abc", 3), raises("abc", -4), raises(nil, 0), raises([" ", 1], 0), raises([" ", 1], 1), raises({ 5 => "\t" }, 5)
class Sub < String
end
p raises(Sub.new(" a"), 0), raises(Sub.new(" a"), 1)
def far(s, i) = s[i] == "a"
p far("abc", 1 << 40), far("abc", -(1 << 40))
def ne(a) = a != "lit"
class Odd
  def !=(o) = o
end
p ne("lit"), ne("x"), ne("lit"), ne(:lit), ne(nil), ne("lit")
