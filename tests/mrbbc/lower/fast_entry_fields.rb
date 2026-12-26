# FAST_ENTRY: a variable that the pools prove set and no Float (initialize sets it, and every write is an Integer, a flag
# or an instance) is read from its slot with no test, and an item of an Array of instances with none for an unboxed Float.
class Unit
  attr_accessor :hp, :up, :mod
  def initialize(hp) = (@hp = hp; @up = true; @mod = [1, 2])
  def alive = @up && @hp > 0
  def twice = @hp + @hp
end

class State
  attr_accessor :unit, :turn
  def initialize = (@unit = [Unit.new(3), Unit.new(0)]; @turn = 0)
end

class Game
  def hp(s, i) = s.unit[i].hp
  def alive(s, i) = s.unit[i].alive
  def sum(s) = s.unit[0].hp + s.unit[1].hp + s.turn
  def mod(s, i, k) = s.unit[i].mod[k]
end

g = Game.new
s = State.new
p g.hp(s, 0), g.hp(s, 1), g.alive(s, 0), g.alive(s, 1), g.sum(s), g.mod(s, 0, 1), s.unit[0].twice
s.unit[1].hp = 9
s.unit[1].up = false
s.turn = 4
p g.hp(s, 1), g.alive(s, 1), g.sum(s), (g.hp(s, 2) rescue "nil"), g.mod(s, 1, -1), g.mod(s, 1, 5)
g.sum(s)
