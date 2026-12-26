# FAST_ENTRY: a small method that only reads starts on its argument words with no frame, and runs its own code from the start
# when a test fails. Each call below takes the fast code or leaves it: small integers, Floats, a big Integer, an overflow, nil,
# a String, another count of arguments, a subclass with its own layout, a variable not set and one holding a Float.
class Unit
  attr_accessor :mask, :present, :extra
  def initialize(mask, present) = (@mask = mask; @present = present)
  def alive = @present && (@mask & 1) == 0
  def dead = (@mask & 1) != 0
  def flags = @mask | 6
  def flip = @mask ^ 3
  def other = @extra
  def bump = @mask + 1
  def differs(x) = @mask != x
end

class Boss < Unit
  def initialize(mask, present)
    super
    @rage = 5
  end
  def rage = @rage - 1
end

class Game
  def clamp(x, lo, hi) = x < lo ? lo : x > hi ? hi : x
  def max(a, b) = a > b ? a : b
  def min(a, b) = a < b ? a : b
  def step(a) = a + 4611686018427387900
  def down(a) = a - 4611686018427387900
  def same(a, b) = a == b
  def pick(a) = a.nil? ? 0 : a
  def sign(a)
    return -1 if a < 0
    return 1 if a > 0
    0
  end
end

class Game
  def given(&b) = b
  def with_default(a, b = 2) = a + b
  def rest(*a) = a
  def keyword(a, k: 1) = a + k
end

g = Game.new
p g.given.nil?, g.given { 3 }.call, g.with_default(1), g.with_default(1, 5), g.rest, g.rest(1), g.keyword(1), g.keyword(1, k: 4)
p g.clamp(5, 1, 9), g.clamp(-5, 1, 9), g.clamp(50, 1, 9), g.clamp(2.5, 1, 9), g.clamp(2, 1.5, 9), g.clamp("b", "a", "c")
p g.clamp(1 << 70, 1, 9), g.clamp(-(1 << 70), 1, 9), g.max(3, 4), g.max(4.5, 4), g.min("a", "b"), g.max(2**64, 1)
p g.step(5), g.step(4611686018427387900), g.down(-5), g.down(-4611686018427387900), g.step(2.0**70) > 1
p g.same(1, 1), g.same(1, 2), g.same(1, 1.0), g.same("a", "a"), g.same(nil, nil), g.sign(-3), g.sign(7), g.sign(0), g.sign(0.5)
u = Unit.new(4, true)
b = Boss.new(3, true)
p u.alive, u.dead, b.alive, b.dead, b.rage, u.flags, u.flip, u.other, u.bump, u.differs(4), u.differs(5), u.differs("x")
u.mask = 1.5
u.extra = 2.5
p (u.alive rescue "raised"), u.other, (u.bump), u.differs(1.5)
u.mask = 1 << 70
p u.dead, u.flags, u.flip, u.bump
u.mask = nil
p (u.dead rescue "no &"), (u.bump rescue "no +"), u.differs(nil)
u.present = nil
p u.alive, Unit.new(2, false).alive, Unit.new(2, 7).alive
u.freeze
p u.alive, u.frozen?
[[1], [1, 2, 3, 4], []].each do |args|
  begin
    g.clamp(*args)
  rescue ArgumentError => e
    puts e.message
  end
end
begin
  g.max(1, nil)
rescue NoMethodError, ArgumentError => e
  puts e.class
end
p [[1, 2], [4, 3]].map { |x, y| g.max(x, y) }
g.max(7, 6)
