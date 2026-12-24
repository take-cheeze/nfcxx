# ARY_OPERAND's assumption broken by a def and an alias in Array: concat is the program's, so the array is made and passed.
class Array
  def concat(o) = [:own, size, o]
end
def cat(a, x) = a.concat([x, 1])
r = [cat([1, 2], 3), cat([], nil)]
r
