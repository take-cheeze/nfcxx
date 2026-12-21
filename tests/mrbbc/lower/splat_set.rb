# A Set splatted into an Array literal, an argument list and a rest parameter gives its elements (vm.c's splat calls to_a); a
# program class with its own to_a still gives that, and a non-Array, non-Set value is the array of itself.
require 'set'
class Bag
  def to_a = [:x, :y]
end
def rest(*items) = items
set = Set.new(%w[a b])
result = [[*set], rest(*set), { "a" => 1, "c" => 2 }.reject { |k, _| [*set].include?(k) }.to_a, [*Bag.new], rest(*Bag.new), [*5], [*nil],
 [*Set.new], rest(*Set[3, 1, 2]).sort]
result
