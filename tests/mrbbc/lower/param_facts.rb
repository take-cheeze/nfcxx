# What every call of a method's name passes (PARAM_FACTS): parameters, attribute writers and readers whose class the whole
# program proves. param_facts_open_*.rb hold programs with calls the rule cannot list.
class Rng
  attr_reader :state
  def initialize(seed) = @state = seed
  def roll(n) = (@state = (@state * 1103515245 + 12345) & 0x7fffffff) % n
end

class Unit
  attr_accessor :hp, :mod, :guard
  def initialize(hp)
    @hp = hp
    @mod = [0, 0]
    @guard = false
  end

  def alive = hp > 0
end

class State
  attr_accessor :rng, :unit, :turn, :order
  def initialize(seed)
    @rng = Rng.new(seed)
    @unit = Array.new(4) { |i| Unit.new(20 + i) }
    @turn = 0
    @order = []
  end
end

class Game
  def start(seed)
    s = State.new(seed)
    s.unit[0].guard = true
    s
  end

  def hit(s, u, t)
    d = s.rng.roll(6) + 1
    d /= 2 if t.guard
    t.hp -= d
    t.mod[u] += d
    s.order << [u, d]
  end

  def over(s) = !s.unit[0].alive || !s.unit[1].alive

  def play(s)
    until over(s)
      s.turn += 1
      2.times do |u|
        next if over(s)
        hit(s, u, s.unit[1 - u])
      end
    end
    s
  end
end

game = Game.new
3.times do |i|
  s = game.play(game.start(i))
  p [s.turn, s.unit[0].hp, s.unit[1].hp, s.unit[0].mod, s.order.size, s.rng.state]
end

# a name with callers of different classes, and one whose variable takes values of two
class Box
  attr_accessor :v, :w
  def initialize
    @v = 1
    @w = [1]
  end
end

def show(x, y) = [x.class, y + 1]
p show(Box.new, 1), show(Unit.new(1), 2.5), show(nil, 3)
b = Box.new
b.w = "text"
b.v += 1
p b.v, b.w.size
b.v = nil
p b.v.nil?, b.w
b.v, b.w = [7], 8
p b.v, b.w
b&.v = :sym
p b.v

# a parameter that the body, or a block of it, sets
def reset(s, n)
  s = s.rng if n == 1
  s.class
end
p reset(game.start(1), 0), reset(game.start(1), 1)
def in_block(s)
  [1].each { s = 5 }
  s.class
end
p in_block(game.start(1))

# a call with a wrong number of arguments never runs the body
def two(a, b) = a.turn + b
p two(game.start(1), 1)
begin
  two(1)
rescue ArgumentError => e
  p e.class
end

# recursion passes what the first call does
def depth(s, n) = n == 0 ? s.turn : depth(s, n - 1)
p depth(game.start(2), 50)

# redo of a while loop in a method with next (JMPUW with no catch table)
def skip(s, n)
  t = 0
  i = 0
  while i < n
    i += 1
    next unless s.unit[i % 4].alive
    t += s.unit[i % 4].hp
  end
  t
end
p skip(game.start(1), 9)
