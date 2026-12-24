# ISA_INLINE for the program's own classes (isa_class_apart): a String, an Array, a Hash and an Integer are of none that stands apart from
# them, an instance of exactly the class is, and the rest walk the superclasses.
class Node; end
class Leaf < Node; end
class Tip < Leaf; end
class Oops < StandardError; end
class Worse < Oops; end
class Liar
  def is_a?(c) = c == Node
end
# what is not apart: subclasses of the core classes, one of an alias of String, a core class reopened, a class made by an expression
class MyStr < String; end
class MyStr2 < MyStr; end
class MyAry < Array; end
class MyHash < Hash; end
Text = String
class FromAlias < Text; end
class Integer
  def twice = self * 2
end
class Made < Class.new(String); end
Named = Leaf
module Shop
  class Node < MyStr; end
  class String; end
  def self.tests(v) = [v.is_a?(Node), v.is_a?(String), v.is_a?(Leaf)]
end
def plain(v) = [v.is_a?(Node), v.is_a?(Leaf), v.kind_of?(Tip), v.is_a?(Oops), v.is_a?(Worse)]
def core(v)
  [v.is_a?(MyStr), v.is_a?(MyStr2), v.is_a?(MyAry), v.is_a?(MyHash), v.is_a?(FromAlias), v.is_a?(Text), v.is_a?(Integer),
   v.is_a?(Made), v.is_a?(Named)]
end
def bits(a) = a.map { |x| x ? "1" : "0" }.join
single = Leaf.new
def single.extra = 1
vals = ["s", "", MyStr.new("m"), MyStr2.new("n"), FromAlias.new("f"), Made.new("q"), [1], MyAry.new, {a: 1}, MyHash.new, 3, -1, 2**40, 1.5, nil,
        true, false, :sym, 1..2, Node.new, Leaf.new, Tip.new, single, Oops.new("o"), Worse.new("w"), Shop::Node.new("sn"), Shop::String.new, Liar.new, Node, Leaf]
[vals.map { |v| bits(plain(v)) }, vals.map { |v| bits(core(v)) }, vals.map { |v| bits(Shop.tests(v)) }, 4.twice]
