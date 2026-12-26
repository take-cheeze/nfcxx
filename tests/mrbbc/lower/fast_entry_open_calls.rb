# FAST_ENTRY: programs in which a call of the fast code's is not the method it knows: a subclass that overrides the callee or
# the reader, an object with a method of its own, an Array subclass with its own [], and operators the program defines.
class Unit
  attr_accessor :hp, :items
  def initialize(hp) = (@hp = hp; @items = [1, 2, 3])
  def low = hp < 5
  def clamp(x) = x < 0 ? 0 : x
  def safe = clamp(hp)
  def item(i) = items[i]
  def none = !hp
  def half = hp >> 1
end

class Boss < Unit
  def clamp(x) = x * 100
  def hp = 3
end

class Odd < Array
  def [](i) = "odd #{i}"
end

class NilClass
  def !
    "not nil"
  end
end

class Game
  def low(x) = x.low
  def hp(x) = x.hp
  def safe(x) = x.safe
  def item(x, i) = x.item(i)
  def none(x) = x.none
  def half(x) = x.half
end

g = Game.new
u = Unit.new(-4)
b = Boss.new(9)
p g.low(u), g.hp(u), g.safe(u), g.item(u, 1), g.none(u), g.half(u)
p g.low(b), g.hp(b), g.safe(b), g.item(b, 1), g.none(b), g.half(b)
own = Unit.new(8)
def own.hp = 1
def own.clamp(x) = "own"
p g.low(own), g.hp(own), g.safe(own), g.half(own)
u.items = Odd.new
u.items << 7 << 8
p g.item(u, 0), u.item(1)
u.hp = nil
p g.none(u)
class Integer
  def >>(n) = "shift #{n}"
end
p Unit.new(8).half, g.half(Unit.new(8))
g.hp(u)
