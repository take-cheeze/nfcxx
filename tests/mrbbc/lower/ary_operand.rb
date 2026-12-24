# ARY_OPERAND: a literal array that is only the right operand of == or !=, the index of a [], or the argument of key?,
# include? or member? is not made; the receivers the runtime does not answer for (a program's class, a subclass, a Hash with a
# default) still get the array. Same-named methods on the program's own class do not turn the rule off.
class Any
  def ==(o) = [:eq, o]
  def [](k) = [:at, k]
  def key?(k) = [:key, k]
  def include?(k) = [:inc, k]
end
class Item
  attr_reader :n
  def initialize(n) = @n = n
  def ==(o) = (o.is_a?(Item) ? n == o.n : n == o)
end
class Key
  attr_reader :n
  def initialize(n) = @n = n
  def eql?(o) = o.is_a?(Key) && n == o.n
  def hash = n % 3
end
class Sub < Hash
  def [](k) = [:sub, k, size]
end
class Shrink
  def initialize(a) = @a = a
  def ==(o) = (@a.clear; true)
end
def eq(x, a) = x == [a, :b]
def eqs(x) = x == ["aa", "", "c"]
def ne(x, a) = x != [a, 2]
def nes(x) = x != ["aa"]
def jump(x, a)
  return :nil if x == [nil]
  if x == [a, 1] then :one
  elsif x == ["w", "z"] then :strs
  else :none
  end
end
def at(h, a, b) = h[[a, b]]
def key(h, a, b) = [h.key?([a, b]), h.has_key?([a, b]), h.include?([a, b]), h.member?([a, b])]
def inc(s, a, b) = s.include?([a, b])
def orset(h, a, b, v) = h[[a, b]] ||= v

r = []
r << [eq([1, :b], 1), eq([1, :b, 2], 1), eq([1], 1), eq([1.0, :b], 1), eq(nil, 1), eq("s", 1), eq(:b, 1), eq(3, 1), eq(1.5, 1)]
r << [eq(Any.new, [7]), eq({1 => 2}, 1), eq([Item.new(4), :b], 4), eq([4, :b], Item.new(4)), eq([[1, [2]], :b], [1, [2]])]
r << [eqs(["aa", "", "c"]), eqs(["aa", "", "d"]), eqs(["aa", ""]), eqs(["aa", :"", "c"]), eqs([Item.new("aa"), "", "c"]), eqs(nil)]
r << eqs(Any.new)
got = eqs(Any.new)[1]
got[0] << "x"
r << got << eqs(Any.new)[1]
r << [ne([1, 2], 1), ne([1, 3], 1), ne(nil, 1), ne(5, 1), ne([1, 2.0], 1), nes(["aa"]), nes(["ab"]), nes([1])]
r << [jump([nil], 1), jump([3, 1], 3), jump(["w", "z"], 0), jump(["w"], 0), jump(nil, 0), jump(Any.new, 0)]
a = [1, :b]
a[0] = Shrink.new(a)
r << eq(a, 1) << a

h = {[1, 2] => :a, ["k", :s] => :b, [1.0, 2] => :c, [[1], nil] => :d, 5 => :e}
r << [at(h, 1, 2), at(h, "k", :s), at(h, 1.0, 2), at(h, [1], nil), at(h, 2, 1), at(h, 1, nil)]
r << key(h, 1, 2) << key(h, 2, 2)
big = {}
60.times { |i| big[[i, i.to_s]] = i }
r << [at(big, 41, "41"), at(big, 41, "42"), at(big, 0, "0"), at(big, 59, "59"), at(big, 1.0, "1"), at(big, Item.new(1), "1")]
r << key(big, 7, "7") << key(big, 7, "8")
d = Hash.new { |hh, k| hh[k] = [k, hh.size] }
r << at(d, 1, 2) << at(d, 1, 2) << at(d, 3, 4) << d.size << d.keys
r << at(Hash.new(9), 1, 2) << at({[1, 2] => nil}, 1, 2)
r << at(Any.new, 1, 2) << [Any.new.key?([1, 2]), Any.new.include?([3])]
s = Sub.new
s[[1, 2]] = 3
r << at(s, 1, 2) << at(s, 2, 2)
u = {[Key.new(1), 2] => :user}
r << [at(u, Key.new(1), 2), at(u, Key.new(4), 2)]
r << orset(h, 1, 2, 0) << orset(h, 8, 9, :new) << at(h, 8, 9) << h.size
r << [inc([[1, 2], 3], 1, 2), inc([[1, 2], 3], 2, 2)]
r << (begin; at(nil, 1, 2); rescue NoMethodError => e; e.class; end)
r << (begin; [1, 2].key?([1, 2]); rescue NoMethodError => e; e.class; end)
r
