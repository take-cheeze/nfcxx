# An Array with an Integer index is read and written in place although the program defines [] and []= on classes of its own; an
# object, a Hash, a subclass of Array (also with the index in range) and an index out of range take the runtime's way.
class Grid
  def initialize = @cells = [1, 2, 3]
  def [](i) = "cell #{@cells[i]}"
  def []=(i, v)
    @cells[i] = v * 10
  end
  def cells = @cells
end
class Row < Array
  def [](i) = "row #{i}"
  def []=(i, v)
    push([i, v])
  end
end
def at(x, i) = x[i]
def put(x, i, v)
  x[i] = v
  x
end
g = Grid.new
row = Row.new
a = [1, 2, 3]
r = [at(g, 1), at(a, 0), at(a, -1), at(a, 3), at(a, -4), at({ 1 => :one }, 1), at("abc", 1)]
r << put(a, 0, 9) << put([1], 3, 4) << put(g, 1, 5).cells << put({}, 1, 2) << put([1, 2], -1, 7)
r << (begin; put([1].freeze, 0, 2); rescue => e; e.class; end) << (begin; put([1], -2, 2); rescue => e; e.class; end)
full = Row.new
full.push(1)
full.push(2)
r << at(full, 0) << at(full, -1) << put(full, 0, 9).size << full.first
r
