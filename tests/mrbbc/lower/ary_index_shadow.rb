# A program class that defines [], []= and size (ary_index_inline.rb's paths with the names defined): the class's own
# methods run for its instances, and an Array's are still the builtins.
class Grid
  def initialize; @cells = {}; end
  def [](i) = @cells.fetch(i, :none)
  def []=(i, v)
    @cells[i] = v * 2
  end
  def size = 99
end

def get(a, i) = a[i]
def set(a, i, v)
  a[i] = v
end
def len(a) = [a.size, a.length]

g = Grid.new
g[3] = 4
set(g, 5, 6)
a = [1, 2, 3]
set(a, 1, :y)
[get(g, 3), get(g, 4), g[5], g.size, get(a, 1), get(a, -1), get(a, 3), len(a), a[0], a.size]
