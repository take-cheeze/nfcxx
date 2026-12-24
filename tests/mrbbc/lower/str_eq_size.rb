# == and != of two Strings, size and length of a String or an Array, and !, which the lowered code or the first test of the
# runtime answers, beside the receivers that have their own.
class Str < String
end
class Loud < String
  def ==(o) = :loud
  def size = :big
end
class Own
  def ==(o) = :eq
  def size = [:size]
  def length = nil
  def ! = :not
end
def eq(a, b) = [a == b, a != b]
def len(x) = [x.size, x.length]
def neg(x) = !x
def nn(x) = !!x
def branch(x)
  return :empty if !x
  !(x == "a") ? :other : :a
end
def err
  yield
rescue NoMethodError => e
  e.class
end
a = "abc"
r = [eq(a, a), eq(a, "abc"), eq(a, "abd"), eq(a, "ab"), eq("", ""), eq("", "a"), eq(a, :abc), eq(:abc, a), eq(a, nil), eq(nil, a)]
r << eq(Str.new("abc"), a) << eq(a, Str.new("abc")) << (Loud.new("abc") == a) << (a == Loud.new("abc")) << (Own.new == a) << eq(1.0, 1)
r << len(a) << len("") << len([1, 2]) << len([]) << len({a: 1}) << len(Str.new("four")) << Loud.new("x").size << len(Own.new) << len("x" * 300)
r << err { len(nil) } << err { len(true) } << err { len(1.5) }
r << [nil, false, true, 0, "", [], :a, 1.5, a].map { |x| [neg(x), nn(x)] } << neg(Own.new) << branch(nil) << branch("a") << branch("b")
r
