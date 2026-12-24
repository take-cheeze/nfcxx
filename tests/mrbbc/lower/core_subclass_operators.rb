# The operators, [] and []= a program defines on its own subclass of Array, String or Hash win over the core class's: the inline
# index of an Array tells an instance of the subclass from an Array.
class Lines < Array
  def [](i) = "at #{i}"
  def []=(i, v)
    push([i, v])
  end
  def <<(x) = "app #{x}"
  def each = "each"
  def +(o) = "plus"
  def ==(o) = "eq"
  def size = 42
end
class Txt < String
  def [](i) = "at #{i}"
  def ==(o) = "eq"
end
class Tab < Hash
  def [](i) = "at #{i}"
  def []=(i, v)
    fetch(i, 0)
  end
end
def at(o, i) = o[i]
def set(o, i, v)
  o[i] = v
  o
end
l = Lines.new
l.push(5)
[l[0], at(l, 0), set(l, 0, 7).length, l << 2, l.each, l + [1], l == 1, [l] == [1], l != 4, [l, 6].index(6), l.size, Txt.new("ab")[0], Txt.new == 1, Tab.new[1], set(Tab.new, 1, 2).size, at([1, 2], 1)]
