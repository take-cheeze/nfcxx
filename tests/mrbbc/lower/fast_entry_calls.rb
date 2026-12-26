# FAST_ENTRY: fast code that reads other objects (readers, Array items, constants), loops and calls other methods' fast code.
# Each call takes it or leaves it: other classes with the reader, nil and Integer receivers, indexes out of range, Floats, a
# callee that leaves or raises, big results, a division by zero.
FREE, HOLD, MAX = 0, 1, 9999
LIMIT = 3

class StateDef
  attr_accessor :halves, :limit
  def initialize(h, l) = (@halves = h; @limit = l)
end

class Unit
  attr_accessor :mask, :hp, :mod, :present
  def initialize(mask, hp) = (@mask = mask; @hp = hp; @mod = [1, 2, 3]; @present = true)
  def dead = (@mask & 1) != 0
  def weak = hp < LIMIT
end

class Ghost
  attr_accessor :hp, :mask
  def initialize = (@hp = -1; @mask = 6)
  def dead = "ghost"
end

class State
  attr_accessor :unit
  def initialize = @unit = [Unit.new(0, 10), Unit.new(3, 20), Unit.new(4, 2)]
end

class Game
  def initialize = @states = [StateDef.new(1, 5), StateDef.new(2, 6), StateDef.new(4, 7)]
  def clamp(x, lo, hi) = x < lo ? lo : x > hi ? hi : x
  def hp_of(s, u) = s.unit[u].hp
  def boosted(s, u, k) = clamp(s.unit[u].hp + s.unit[u].mod[k], 1, MAX)
  def halved(x, k)
    m = x.mask
    half = 0
    i = 0
    while m != 0
      half |= @states[i].halves >> k & 1 if m & 1 != 0
      m >>= 1
      i += 1
    end
    half
  end
  def state(x) = x.mask == 0 ? FREE : HOLD
  def reaches(s, t) = s.unit[t].present && !s.unit[t].dead
  def weak(s, t) = s.unit[t].weak
  def twice(x) = x.hp * 2
  def part(x, d) = x.hp / d
  def shifted(a, b) = a >> b
  def first(a) = a[0]
  def at(a, i) = a[i]
  def count(s)
    n = 0
    u = 0
    while u < 3
      n += 1 unless s.unit[u].dead
      u += 1
    end
    n
  end
end

g = Game.new
s = State.new
p g.hp_of(s, 0), g.hp_of(s, 2), g.hp_of(s, -1), g.boosted(s, 1, 2), g.boosted(s, 0, -1), g.count(s)
p g.halved(s.unit[1], 0), g.halved(s.unit[1], 1), g.halved(s.unit[2], 2), g.state(s.unit[0]), g.state(s.unit[1])
p g.reaches(s, 0), g.reaches(s, 1), g.weak(s, 0), g.weak(s, 2), g.twice(s.unit[1]), g.part(s.unit[1], 3)
ghost = Ghost.new
p g.twice(ghost), g.part(ghost, 2), g.state(ghost), g.halved(ghost, 1)
s.unit[1] = ghost
p g.hp_of(s, 1), (g.reaches(s, 1) rescue "no present"), g.count(s), (g.weak(s, 1) rescue "no weak")
[[s, 5], [nil, 0], [7, 0]].each do |a, b|
  begin
    p g.hp_of(a, b)
  rescue NoMethodError, TypeError => e
    puts e.class
  end
end
u = s.unit[0]
u.hp = 2.5
p g.twice(u), g.part(u, 2), g.boosted(s, 0, 0), g.weak(s, 0)
u.hp = 1 << 40
p g.twice(u), g.part(u, 3), g.boosted(s, 0, 1)
u.hp = -7
p g.part(u, 2), g.twice(u), g.part(u, -2), (g.part(u, 0) rescue "zero")
u.mod = nil
p (g.boosted(s, 0, 0) rescue "no []")
u.mod = { 0 => 5 }
p g.boosted(s, 0, 0)
u.mod = "abc"
p (g.boosted(s, 0, 0) rescue "raised")
u.mask = nil
p g.state(u), (g.halved(u, 0) rescue "no !=")
p g.shifted(256, 2), g.shifted(-256, 2), g.shifted(1, 70), g.shifted(8, -2), g.shifted(1 << 70, 68), (g.shifted(1, nil) rescue "raised")
p g.first([4, 5]), g.first([]), g.first("xy"), g.first({ 0 => 1 }), g.at([1, 2, 3], -1), g.at([1, 2, 3], 3), g.at([1, 2, 3], 1..2), g.at([1.5], 0)
p g.at([nil, false], 1), g.at([:a], 0), g.at([[1]], 0), g.at([1, 2].freeze, 0)
g.count(s)
