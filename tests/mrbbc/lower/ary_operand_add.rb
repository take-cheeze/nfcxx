# ARY_OPERAND of + and concat: the items of a literal array that is only appended are copied from their registers. The
# receivers the runtime does not answer for (a program's object, a String, a frozen Array, nil) still get the array.
class Path
  attr_reader :parts
  def initialize(p) = @parts = p
  def +(o) = [:plus, o]
  def concat(o) = [:cat, o]
end
def add(a, x) = a + [x, :z]
def add1(a, x) = a + [x]
def cat(a, x) = a.concat([x, "s"])
def grow(n)
  v = []
  i = 0
  while i < n
    v += [i, i * 0.5]
    i += 1
  end
  v
end
def mixed(v, x)
  v = v + 1.5 if v.is_a?(Float)
  v += [x] unless v.is_a?(Float)
  v
end
def err
  yield
rescue TypeError, NoMethodError, FrozenError => e
  e.class
end
r = []
a = [1, "k"]
b = add(a, 2)
r << b << a << add1([], a) << add1(b, nil)
r << b.equal?(a) << grow(5) << mixed([], 2.5) << mixed(1.0, 2)
c = cat(a, 3.5)
r << c.equal?(a) << a.size << a
s = [1, 2]
r << add1(s, s) << s.concat([s.size, s[0]])
keep = "lit"
d = add1(["x"], keep)
d[1] << "!"
r << keep << d
r << add(Path.new([1]), 5) << cat(Path.new([1]), 6)
r << err { add(nil, 1) } << err { add("str", 1) } << err { add(3, 1) } << err { add(1.5, 1) } << err { cat([1].freeze, 1) }
r << [1.5, 2.5].sum << add1([1.5, 2.5], 3.5)
list = ["ab", :ab, 7, nil, 2.0, "", [1]]
r << ["ab", :ab, 7, nil, 2, "", [1], "a", :a, 8, false, 3.0, [2]].map { |x| list.include?(x) }
class Wipe
  def initialize(l) = @l = l
  def ==(o) = (@l.clear; false)
end
w = []
w << Wipe.new(w) << "q" << 5
r << w.include?("q") << w.size
r
