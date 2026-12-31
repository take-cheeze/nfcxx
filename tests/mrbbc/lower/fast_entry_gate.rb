# FE_GATE: a body without a loop reads the budgets of its call sites with fast code in place as one word at its entry, and a
# site tests its bit of it (and, for a call on self, makes no test of the body's guard: the word has every bit set where
# the guard failed). The fast code's jump on a slot's word tests its truth first and the Float's word only where it looks
# false, the body's own read of a slot has one test for unset and an unboxed Float, and a comparison right before its jump
# gives each way its constant. What the program does to them: a site that always leaves, one that leaves for a while and
# one that leaves every other time, a body entered again while a site is over its budget (a recursion), a receiver the
# guard fails for (a subclass with another layout, a singleton, a frozen object), a Float, an unset variable, nil and false
# in a slot that is jumped on, and comparisons of Integers, Floats and other values on both ways.
class Meter
  def initialize(flag, level)
    @flag = flag
    @level = level
    @count = 0
    @alt = 0
  end
  attr_reader :count, :alt, :level

  def flag? = @flag ? 1 : 0
  def unless_flag = @flag ? :set : :clear
  def bump
    @count += 1
  end
  def grow(x) = @level + x
  def flip(i)
    @alt += i.odd? ? 1 : 0.5
  end
  def flag=(v)
    @flag = v
  end
  def level=(v)
    @level = v
  end

  # no loop: the sites' budgets are one word
  def step(i)
    r = flag?
    bump
    r += grow(i)
    flip(i)
    r
  end
  def cmp(x)
    out = 0
    out += 1 if @level == x
    out += 2 if @level != x
    out += 4 if @level < x
    out += 8 if @level <= x
    out += 16 if @level > x
    out += 32 if @level >= x
    out
  end
  def twice(i, depth)
    r = step(i)
    r += twice(i + 1, depth - 1) if depth > 0
    r
  end
  def state = [unless_flag, flag?, @level, @count]
end

class Marked < Meter
  def initialize(flag, level)
    @mark = :m
    super
  end
end

def run(m, n)
  sum = 0
  n.times { |i| sum += m.step(i) }
  [sum, m.count, m.alt, m.state]
end

p run(Meter.new(true, 3), 2000)
p run(Meter.new(nil, 3), 2000)
p run(Meter.new(false, 1.5), 2000)
p run(Marked.new(true, 3), 2000)
p run(Class.new(Meter).new(0.25, 2), 1500)
s = Meter.new(true, 7)
def s.bump
  @count += 10
end
p run(s, 1200)

# the variable jumped on holds a Float, then nothing, then false; a level that is a Float for a while (grow's fast code leaves)
m = Meter.new(2.5, 1)
p m.state
m.flag = nil
p m.state
m.flag = false
p m.state
out = []
3.times do |round|
  m.level = round == 1 ? 0.5 : round
  out << run(m, 3000)[0]
end
p out
m.remove_instance_variable(:@flag)
p m.state
p m.twice(1, 40)
m.level = 2.0
p m.twice(1, 400)
m.level = 2
p m.twice(1, 40)

f = Meter.new(true, 1).freeze
begin
  f.step(1)
rescue FrozenError => e
  p e.class
end
p [f.flag?, f.unless_flag, f.grow(2), f.cmp(1)]

[1, 2, 0, -3, 1.0, 2.5, 4611686018427387903].each do |lv|
  c = Meter.new(true, lv)
  p [0, 1, 2, 1.0, 2.5, -4611686018427387904].map { |x| c.cmp(x) }
end
c = Meter.new(true, "b")
p [c.cmp("a"), c.cmp("b"), c.cmp("c")]
c = Meter.new(true, nil)
begin
  c.cmp(1)
rescue NoMethodError => e
  p e.class
end
c = Meter.new(true, 1)
begin
  c.cmp(nil)
rescue ArgumentError, NoMethodError, TypeError => e
  p e.class
end
c.cmp(1)
