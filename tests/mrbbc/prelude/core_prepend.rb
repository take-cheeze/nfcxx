# a module prepended to a core class comes before the class's builtins, and its super runs the builtin
module Loud
  def map; super.reverse; end
  def first(*a) = [:loud, super]
  def size = super + 100
end
class Array; prepend Loud; end
p [1, 2].map { |x| x + 1 }, [1, 2].first, [1, 2].first(1), [1].size, [3, 4].sum
module Up; def upcase = super + "!"; def length = 9; end
String.prepend(Up)
p "ab".upcase, "ab".length, "ab".size
module HM; def fetch(k, d = nil) = [super]; end
Hash.prepend(HM)
h = { a: 1 }
p h[:a], h.fetch(:a), h.fetch(:z, 2)
p Array.ancestors.first(2)
