# A class that defines prepend and append (and unshift) of its own, forwarding to an Array: the Array's builtin answers an Array
# receiver, the program's method an object, and Array#one?/all? as a Symbol block (reject(&:one?)).
class Stack
  def initialize = @items = []
  def prepend(x) = @items.prepend(x)
  def append(x) = @items.append(x)
  def unshift(*xs) = @items.unshift(*xs)
  def to_a = @items
end
s = Stack.new
s.append(2)
s.prepend(1)
s.unshift(9, 8)
arr = [3]
arr.prepend(2)
arr.unshift(0, 1)
[s.to_a, arr, [[1], [2, 3], [], [4, 5, 6]].reject(&:one?), [[1], [2, 3]].select(&:all?), [[nil, 1], [1]].select(&:all?)]
