# RANGE_INDEX: a Range literal that is only the index of [] is not made for a String or an Array with Integer or nil bounds.
# Any other receiver gets the Range, and bounds of another class raise as they do for one.
class Own
  def [](r) = [:own, r, r.exclude_end?]
end
class Str < String
  def [](r) = [:str, r]
end
class Ary < Array
end
def inc(s, a, b) = s[a..b]
def exc(s, a, b) = s[a...b]
def from(s, a) = s[a..]
def upto(s, b) = s[..b]
def mid(s) = s[1..-2]
def open?(s, i) = s[i..i] == "("
def quoted?(s) = s[0...1] != "x"
def err
  yield
rescue TypeError, ArgumentError, NoMethodError, RangeError => e
  e.class
end
r = []
["hello", "", [1, 2, 3, 4], []].each do |s|
  [[0, 1], [1, -1], [-2, -1], [3, 1], [5, 9], [6, 9], [-9, 2], [0, 100], [nil, 2], [2, nil], [0, -9]].each do |a, b|
    r << inc(s, a, b) << exc(s, a, b)
  end
  r << from(s, 1) << upto(s, 1) << mid(s)
end
r << inc(Own.new, 1, 2) << exc(Own.new, 1, 2) << inc(Str.new("abc"), 0, 1) << inc(Ary.new.push(1, 2, 3), 0, 1).size
r << open?("a(", 1) << open?("a(", 0) << quoted?("xy") << quoted?("y")
r << err { inc("abc", "a", "b") } << err { inc("abc", 0, "b") } << err { inc([1], :a, :b) } << err { inc(nil, 0, 1) }
r << inc({(1..2) => :hit}, 1, 2) << inc({(1..2) => :hit}, 1, 3)
# the slice is a new object, and the receiver is as it was
a = ["p", "q", "s"]
b = inc(a, 0, 1)
b << "new"
b[0] << "!"
s = "abcdefghijklmnopqrstuvwxyz" * 4
t = inc(s, 10, 80)
t << "."
u = from(s, 2)
s << "tail"
r << a << b << t << s.size << u.size
def sum(l) = l.empty? ? 0 : l[0] + sum(l[1..])
r << sum([1, 2, 3, 4])
# a rest parameter and an array argument that are not made (vrest_plan, vargs_body) keep the ordinary way
def rest(*a) = a[1..2]
def rest_exc(*a) = a[0...-1]
def pair(p, i) = p[0] + p[i..].size
x = 4
r << rest(1, 2, 3, 4) << rest(1) << rest << rest_exc(1, 2) << rest_exc << pair([x, x + 1], 1) << pair([x, 2, 3], 0)
r
