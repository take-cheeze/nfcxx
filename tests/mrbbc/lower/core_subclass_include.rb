# The methods of a module that a subclass of Array, String or Hash includes or prepends win over the core class's, builtin names
# too, and a class's own method wins over an included one.
module Wipe
  def clear = "wiped #{size}"
  def push(x) = "pushed #{x}"
  def first = "f"
  def [](i) = "at #{i}"
  def <<(x) = "app #{x}"
  def each = "each"
  def join(s = "") = "join"
  def -(o) = "minus"
end
class Lines < Array
  include Wipe
end
class Txt < String
  include Wipe
end
class Tab < Hash
  include Wipe
end
class More < Lines
  def first = "own"
end
module Loud
  def size = 100
  def last = "loud"
end
class Front < Array
  prepend Loud
  def last = "own"
end
def idx(o, i) = o[i]
def low(o) = [o.clear, o.push(1), o.first, idx(o, 0), o << 2, o.each, o.join(","), o - o]
a = [3, 4]
[low(Lines.new), low(Txt.new("abc")), low(Tab.new), low(More.new), Front.new.size, Front.new.last, idx(a, 1), a.first, a.join("-"), Lines.new.length]
