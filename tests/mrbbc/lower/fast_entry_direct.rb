# FAST_ENTRY: a method's own code calls another method's fast code first (fe_wrap), and makes the call it would have made
# where that leaves: Floats, nil, a callee that raises, a receiver of another class, and a callee the subclass overrides.
class Unit
  attr_accessor :hp, :mask
  def initialize(hp, mask) = (@hp = hp; @mask = mask)
  def alive = (@mask & 1) == 0
  def bonus(n) = @hp + n
end

class Elite < Unit
  def bonus(n) = "elite #{n}"
end

class Game
  def clamp(x, lo, hi) = x < lo ? lo : x > hi ? hi : x
  def twice(x) = x + x
  def report(units, lo, hi)
    out = []
    units.each do |u|
      out << "#{u.alive ? 'up' : 'down'} #{clamp(u.hp, lo, hi)} #{twice(u.hp)}"
    end
    out
  end
  def total(units)
    sum = 0
    i = 0
    while i < units.size
      u = units[i]
      sum = sum + clamp(u.bonus(1), 0, 100) if u.alive
      i += 1
    end
    "total #{sum}"
  end
  def label(x) = "<#{twice(x)}>"
end

g = Game.new
us = [Unit.new(5, 0), Unit.new(500, 1), Unit.new(-3, 2)]
p g.report(us, 0, 100), g.total(us), g.label(4), g.label(2.5), g.label("ab"), g.label(1 << 62)
us[0].hp = 7.5
us[2].mask = nil
p (g.report(us, 0, 100) rescue "raised"), g.report(us[0, 2], 0.5, 9.5), (g.total(us) rescue "raised")
us[2].mask = 0
p g.total(us), (g.total([Elite.new(1, 0)]) rescue "raised"), (g.total([nil]) rescue "raised"), (g.label(nil) rescue "raised")
g.label(21)
