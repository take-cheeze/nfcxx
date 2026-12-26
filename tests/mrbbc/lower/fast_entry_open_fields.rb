# FAST_ENTRY: programs in which a variable is not always what its writes in sight say: a Float or nil assigned through the
# writer, a subclass that sets it otherwise, an Array that takes another class's instance or a Float.
class Unit
  attr_accessor :hp, :up
  def initialize(hp) = (@hp = hp; @up = true)
  def twice = @hp + @hp
  def alive = @up && @hp > 0
end

class Odd < Unit
  def initialize(hp) = @up = hp
end

class Other
  def hp = "other"
end

class State
  attr_accessor :unit
  def initialize = @unit = [Unit.new(3), Unit.new(1)]
end

class Game
  def hp(s, i) = s.unit[i].hp
  def twice(s, i) = s.unit[i].twice
  def alive(s, i) = s.unit[i].alive
end

g = Game.new
s = State.new
p g.hp(s, 0), g.twice(s, 0), g.alive(s, 1)
s.unit[0].hp = 2.5
p g.hp(s, 0), g.twice(s, 0), g.alive(s, 0)
s.unit[0].hp = nil
p g.hp(s, 0), (g.twice(s, 0) rescue "raised"), (g.alive(s, 0) rescue "raised")
s.unit[0] = Odd.new(7)
p g.hp(s, 0), (g.twice(s, 0) rescue "raised"), (g.alive(s, 0) rescue "raised")
s.unit[1] = Other.new
p g.hp(s, 1), (g.twice(s, 1) rescue "raised")
s.unit[1] = 1.5
p (g.hp(s, 1) rescue "raised")
s.unit << 2.5
p (g.hp(s, 2) rescue "raised"), s.unit.size
