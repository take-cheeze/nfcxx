# ARY_FACTS and solid variables in a body's own code: an Array the facts prove is read and written with no test of its kind,
# a small-integer index with none of its tag, and a variable the pools prove set is read from its slot. The cases that
# leave the inline path or break the proof: indexes out of range and negative, a frozen Array, an Array subclass with its own
# [], a subclass whose initialize sets the variable otherwise, allocate, and the variable set or removed by reflection.
class UnitX
  attr_accessor :hp
  def initialize(h) = @hp = h
  def twice = @hp + @hp
  def more = @hp > 1
  def get = @hp
end
class Odd < UnitX
  def initialize; end
end
class Flt < UnitX
  def initialize = @hp = 1.5
end
def run(u) = [(u.twice rescue "raised"), (u.more rescue "raised"), u.get, u.hp]
p run(UnitX.new(3)), run(Odd.new), run(Flt.new)
us = [UnitX.new(1), Odd.new, Flt.new]
p us.map { |u| (u.twice rescue "raised") }
class UnitX
  attr_accessor :hp
  def initialize(h) = @hp = h
  def twice = @hp + @hp
end
class Game
  def hp2(u) = u.hp + u.hp
  def make(f) = f ? UnitX.new(2) : UnitX.new(3)
  def direct(f) = (u = make(f); u.hp + 1)
end
g = Game.new
a = UnitX.allocate
p (a.twice rescue "raised"), (g.hp2(a) rescue "raised"), g.hp2(UnitX.new(2)), g.direct(true)
b = UnitX.new(4)
b.instance_variable_set(:@hp, 2.5)
p b.twice, g.hp2(b)
c = UnitX.new(5)
c.remove_instance_variable(:@hp)
p (c.twice rescue "raised"), (g.hp2(c) rescue "raised")
class Odd2 < Array
  def [](i) = "odd #{i}"
end
class Grid
  def initialize = (@cells = [1, 2, 3, 4]; @n = 4)
  def sum
    t = 0
    i = 0
    while i < @n
      t += @cells[i]
      i += 1
    end
    t
  end
  def at(i) = @cells[i]
  def put(i, v) = (@cells[i] = v; @cells)
  def last = @cells[-1]
  def freeze_cells = @cells.freeze
  def swap(o) = (@cells = o)
  def grow = (@n = 6)
end
g = Grid.new
p g.sum, g.at(0), g.at(-1), g.at(4), g.at(-5), g.put(1, 9), g.put(-1, 7), g.put(6, 1).size, g.last
g.freeze_cells
p (g.put(0, 1) rescue "frozen"), g.at(0), g.sum
h = Grid.new
h.grow
p (h.sum rescue "raised")
k = Grid.new
k.swap(Odd2.new)
p k.at(1), (k.sum rescue "raised")
k.swap(nil)
p (k.at(0) rescue "raised")
g.at(1)
