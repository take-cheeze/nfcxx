# FAST_ENTRY: fast code that writes. A write is logged, and leaving after one undoes them all before the method's own code
# starts over, so each call below changes what a plain call would, once: a Float or nil met after a write, an exception
# after a write, a frozen receiver, more writes than the log holds, an Array that must grow, a callee that leaves.
class Rng
  attr_reader :x
  def initialize(seed) = @x = seed | 1
  def step
    x = @x
    x ^= (x << 13) & 0xffffffff
    x ^= x >> 17
    x ^= (x << 5) & 0xffffffff
    @x = x
  end
  def range(lo, hi) = lo + ((step * (hi - lo + 1)) >> 32)
  def percent(p) = range(0, 99) < p
end

class Unit
  attr_accessor :hp, :sp, :hits, :log
  def initialize(hp) = (@hp = hp; @sp = 5; @hits = 0; @log = [0, 0, 0, 0])
  def hurt(d)
    @hits = @hits + 1
    @hp = @hp - d
  end
  def spend(n)
    @sp -= n
    @sp = 0 if @sp < 0
    @sp
  end
  def note(i, v)
    @log[i] = v
    @log[i] + 1
  end
  def fill(v)
    i = 0
    while i < 4
      @log[i] = v
      i += 1
    end
    @hits + v
  end
  def twice(d) = (hurt(d); hurt(d))
  def late = (@hits += 1; @late = 3)
end

class Game
  def hit(u, d) = (u.hp = u.hp - d; u.hits = u.hits + 1; u.hp)
  def many(a)
    i = 0
    while i < a.size
      a[i] = a[i] + 1
      i += 1
    end
    a
  end
  def swap(a, i, j) = (t = a[i]; a[i] = a[j]; a[j] = t; a)
  def roll(r, u) = (u.hurt(r.range(1, 6)); u.hp)
  def shl(a, b) = a << b
  def mul(a, b) = a * b
end

r = Rng.new(12345)
p r.step, r.step, r.range(1, 6), r.range(0, 99), r.percent(50), r.x
g = Game.new
u = Unit.new(100)
p u.hurt(3), u.hits, u.hurt(1.5), u.hits, (u.hurt(nil) rescue "raised"), u.hits, u.hp
p u.spend(2), u.spend(9), u.sp, u.note(1, 7), u.note(-1, 8), u.log, (u.note(9, 1) rescue "raised"), u.log.size
u.log = [0, 0, 0, 0]
p u.note(1, 2.5), (u.note(2, "s") rescue "raised"), u.log, u.fill(6), u.log, u.fill(1.5), u.log, u.hits
u.hp = 50
p u.twice(4), u.hits, u.twice(0.5), u.hits, g.hit(u, 2), g.hit(u, 0.25), u.hits, g.roll(r, u), u.hits
p g.many([1, 2, 3]), g.many((1..40).to_a).sum, g.many([1, 2.5, 3]), (g.many([1, nil, 3]) rescue "raised")
a = [1, 2, 3]
p g.swap(a, 0, 2), g.swap(a, 0, -1), (g.swap(a, 0, 5)), a.size, g.swap([:a, "b"], 0, 1)
f = Unit.new(9).freeze
p (f.hurt(1) rescue "frozen"), f.hits, f.hp, (g.hit(f, 1) rescue "frozen"), f.hp
z = [1, 2].freeze
p (g.swap(z, 0, 1) rescue "frozen"), z, (g.many(z) rescue "frozen"), z
n = Unit.new(1)
p n.late, n.hits, n.late, n.hits
p g.shl(1, 4), g.shl(-3, 2), g.shl(1, 61), g.shl(1, 62), g.shl(1, 70), g.shl(5, -1), g.shl(1 << 40, 30)
p g.mul(3, 4), g.mul(1 << 31, 1 << 20), g.mul(1 << 35, 1 << 30), g.mul(-(1 << 39), 1 << 19), g.mul(2.5, 2), g.mul(1 << 31, 1 << 31)
h = Unit.new(0)
40.times { g.hit(h, 1) }
h.hits
