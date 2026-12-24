# CHR_EQ: a character of a String that is only compared with a literal or asked for by include? is not made. The receivers and
# indexes the runtime does not answer for (an Array, a Hash, a program's object, a String of a program's class, an index out of
# range) go the ordinary way, and a def on the program's own class does not turn the rule off.
class Own
  def [](i) = Tag.new(i)
  def include?(x) = [:inc, x]
end
class Tag
  def initialize(i) = @i = i
  def ==(o) = [:eq, @i, o]
  def !=(o) = [:ne, @i, o]
end
class Str < String
  def include?(x) = [:str, x]
end
class Any
  def ==(o) = o == "b"
end
WS = " \t"
LIST = ["a", :b, 3, nil, "cc", ""]
ANYS = ["z", Any.new]
def eq(s, i) = s[i] == "a"
def ne(s, i) = s[i] != "a"
def eq2(s, i) = s[i] == "ab"
def eq0(s, i) = s[i] == ""
def ne2(s, i) = s[i] != "ab"
def first(s) = s[0] == "x"
def first_ne(s) = s[0] != "x"
def ws(s, i) = WS.include?(s[i])
def sign(s, i) = "+-".include?(s[i])
def list(s, i) = LIST.include?(s[i])
def inc(l, s, i) = l.include?(s[i])
def inc0(l, s) = l.include?(s[0])
def word_end(s, i)
  n = s.size
  i += 1 while i < n && !WS.include?(s[i]) && s[i] != "(" && s[i + 1] != ")" && s[i] != '"'
  i
end
def kind(s, i)
  if s[i] == "(" then :open
  elsif s[i] == ")" || s[i] == "]" then :close
  elsif s[i] != "\n" then :other
  else :line
  end
end
def err
  yield
rescue NoMethodError, TypeError => e
  e.class
end
r = []
r << [eq("abc", 0), eq("abc", 1), eq("cba", -1), eq("abc", 9), eq("abc", -9), eq("", 0)]
r << [ne("abc", 0), ne("abc", 1), ne("cba", -1), ne("abc", 9), ne("", 0)]
r << [eq2("ab", 0), eq2(["ab"], 0), eq0("a", 0), eq0("", 0), ne2("ab", 0), ne2(["ab"], 0)]
r << [eq(["a", "b"], 0), eq(["a", "b"], 1), ne(["a", 1], 1), eq({1 => "a"}, 1), ne({1 => "a"}, 1), eq({}, 1)]
r << eq(Own.new, 4) << ne(Own.new, 5) << eq(Str.new("ab"), 0) << ne(Str.new("ab"), 1)
r << [first("xy"), first("y"), first(""), first(["x"]), first([]), first_ne("xy"), first_ne(""), first_ne(["y"])]
r << [ws("a b", 1), ws("a b", 0), sign("+1", 0), sign("+1", 1)]
r << [list("abc", 0), list("abc", 1), list("abc", 2), list([:b, nil, 4], 0), list([:b, nil, 4], 1), list([:b, nil, 4], 2), list("a", 7)]
r << [inc(ANYS, "zb", 0), inc(ANYS, "zb", 1), inc(ANYS, "zc", 1), inc({"k" => 1}, "k", 0), inc({"k" => 1}, "j", 0)]
r << inc(Own.new, "q", 0) << inc(Str.new("q"), "q", 0) << inc0("xyz", "zoo") << inc0(ANYS, "b") << inc0(["b"], ["b"])
got = inc(Own.new, "q", 0)[1]
got << "!"
r << got
r << word_end("ab cd", 0) << word_end("ab(cd", 0) << word_end("abcd", 0) << word_end('a"b', 0) << word_end("abc)", 0)
r << "()]x\n".size.times.map { |i| kind("()]x\n", i) }
r << err { eq(nil, 0) } << err { ws(nil, 0) } << err { ws("", 0) } << err { inc(nil, "a", 0) }
bytes = "\xff\x80".b
r << [bytes[0] == "\xff", bytes[1] != "\x80", bytes[0] == "a"]
def high(s, i) = [s[i] == "\xff", s[i] != "\xff"]
r << high(bytes, 0) << high(bytes, 1)
r
