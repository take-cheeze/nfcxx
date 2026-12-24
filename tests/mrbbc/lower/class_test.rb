# ISA_INLINE (class_test): x.is_a?(C) and `when C` for a C that is a core class, a class of the program, a class read as A::B, and
# one inside a method that is lowered in place.
class Node; end
class Leaf < Node; end
class Str < String; end
class Ary < Array; end
module Shop
  class Item; end
  class Sale < Item; end
  class Text < String; end
  Alias = String
  module Deep
    class Far < Item; end
  end
end
class Array
  def second = self[1]
end
# classes whose own === answers
class Always
  def self.===(x) = true
end
class Kin
  class << self
    def ===(x) = x == 7
  end
end
class Holder
  class Inner; end
end
class Sub < Holder
  def kind(v)
    case v
    when Inner then :inner
    else :no
    end
  end
end
def pick(v)
  case v
  when Leaf then :leaf
  when Node then :node
  when Shop::Sale then :sale
  when Shop::Item, Shop::Deep::Far then :item
  when Shop::Text then :text
  when Str then :str
  when Array then :ary
  when Integer then :int
  when String then :string
  when Hash then :hash
  when Kin then :seven
  else :other
  end
end
def paths(v)
  [v.is_a?(Shop::Item), v.is_a?(Shop::Deep::Far), v.kind_of?(Shop::Text), v.is_a?(Shop::Alias), v.is_a?(Integer), v.is_a?(Array),
   Shop::Alias === v, Shop::Item === v, Always === v, Kin === v, v.is_a?(Ary)]
end
def node?(v) = v.is_a?(Node)
def text?(v) = v.is_a?(Str)
def int?(v) = v.kind_of?(Integer)
def inlined(v) = [node?(v), text?(v), int?(v)]
# the value tested is the class itself, and the class is in a register that the test reads
def itself(c) = [Node === Node, c === c, Node === c]
def bits(a) = a.map { |x| x ? "1" : "0" }.join
one = Leaf.new
def one.extra = 1
vals = [Node.new, Leaf.new, one, Shop::Item.new, Shop::Sale.new, Shop::Deep::Far.new, Shop::Text.new("t"), Str.new("s"), "s", "",
        [1, 2], Ary.new, {a: 1}, 7, -3, 2**40, 1.5, nil, true, false, :sym, 1..2, Node, Shop, Holder::Inner.new]
same = [itself(Node), itself(Leaf), [3, 4].second]
[vals.map { |v| pick(v) }, vals.map { |v| bits(paths(v)) }, vals.map { |v| bits(inlined(v)) }, vals.map { |v| Sub.new.kind(v) }, same]
