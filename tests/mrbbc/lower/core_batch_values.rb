# String(), Array#shift(n), String#dump and byteindex, Range.new, Hash.new(capacity:), Set#flatten, singleton_methods
def msg
  yield
rescue ArgumentError, TypeError, IndexError, RuntimeError => x
  x.message
end
class ToStr
  def to_str = "q"
end
class ToS
  def to_s = "z"
end
module Two
  def self.a = 1
  def self.b = 2
end
class Base
  def self.a = 1
end
class Sub < Base
  def self.b = 2
end
module Ext
  def z = 1
end
o = Object.new
def o.foo = 1
x = [1, 2, 3]
y = [1, 2]
ext = Object.new
ext.extend(Ext)
[String(12), String(nil), String(:a), String(ToStr.new), String(ToS.new),
 x.shift(2), x, y.shift(5), y, [1].shift(0), msg { [1].shift(-1) }, msg { [1].freeze.shift(1) },
 "a\"b\n\u00e9".dump, "tab\t\e\0 \#{x} #x".dump, "\u{1f600}".dump, "\u00e9".b.dump,
 "abc".byteindex("c"), "abcabc".byterindex("b"), "hello".byterindex("l", -3),
 Range.new(1, 3), Range.new(1, 3, true).to_a, Range.new(1, nil).first(2), Range.new("a", "c").to_a,
 msg { Range.new(1, "a") }, msg { Range.new(1) }, Range.new(1, 2) == (1..2), Range.new(1, 2).frozen?, (1..2).frozen?,
 Hash.new(3).default, Hash.new { 3 }.default, Hash.new(capacity: 10).size,
 { a: 1, b: 2 }.transform_keys(b: :c).keys, { a: 1, b: 2 }.transform_keys(b: :c) { |k| k.to_s }.keys,
 Set[1, Set[2, Set[3]]].flatten.to_a, o.singleton_methods, Two.singleton_methods.sort, Sub.singleton_methods.sort,
 ext.singleton_methods, "x".concat(ToStr.new)]
