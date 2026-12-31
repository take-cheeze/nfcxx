# FAST_ENTRY's edges: a jump right behind a comparison branches on the comparison itself, x + 1 and x - 1 test their
# overflow with one comparison, an index of an Array counts from the end when it is negative, and a call that fast code
# answered goes on behind the call's test for an unwinding. IVAR_DIRECT's guard tests the class's family with one
# comparison, and a variable that is unset reads as nil through the slot's one test. A run-time accessor's body is made at
# its call. The program breaks each in turn: the largest and smallest small integers, indexes out of the Array on both
# sides, a frozen receiver, a variable never set, a subclass, a singleton method and an accessor that a method replaces,
# and a call that leaves by an exception, by a break and by a return from a block behind fast code that left.
class Ring
  attr_reader :items, :count, :last
  def initialize(n)
    @items = Array.new(n) { |i| i * 2 }
    @count = 0
    @limit = n
    @last = nil
  end
  def at(i) = @items[i]
  def put(i, v)
    @items[i] = v
  end
  def bump
    @count += 1
  end
  def drop
    @count -= 1
  end
  def under?(x)
    if x < @limit
      @last = x
      true
    else
      false
    end
  end
  def clamp(x)
    x = 0 if x < 0
    x = @limit - 1 if x >= @limit
    x
  end
  def same?(x) = x == @count
  def count=(v)
    @count = v
  end
  def never = @never
  def walk(from, to)
    r = []
    i = from
    while i <= to
      r << at(i)
      i += 1
    end
    r
  end
  def steps(n)
    i = 0
    while i < n
      bump
      under?(i)
      i += 1
    end
    [@count, @last]
  end
end

class WideRing < Ring
  def initialize(n)
    super
    @extra = :wide
  end
  def extra = @extra
end

class OddRing < WideRing
  def at(i) = super(i).to_s
end

r = Ring.new(4)
p r.walk(-6, 5)
p r.steps(6)
p [r.clamp(-3), r.clamp(2), r.clamp(9), r.same?(6), r.same?(7), r.never]
r.put(-1, :end)
r.put(0, :start)
p r.items
begin
  r.put(-9, 1)
rescue IndexError => e
  p e.class
end
r.put(6, :far)
p r.items

big = 4611686018427387903
r.count = big
p [r.bump, r.bump == big + 2, r.count > big]
r.count = -big - 1
p [r.drop < -big, r.drop == -big - 3]
r.count = 1.5
p [r.bump, r.drop, r.same?(1.5)]
r.count = "s"
begin
  r.bump
rescue TypeError, NoMethodError => e
  p e.class
end

w = WideRing.new(3)
o = OddRing.new(3)
p [w.walk(-1, 1), w.steps(2), w.extra, o.walk(-1, 1), o.steps(4), o.never]

f = Ring.new(2).freeze
begin
  f.bump
rescue => e
  p e.class
end
p [f.count, f.at(-1), f.under?(9)]
begin
  f.under?(0)
rescue => e
  p e.class
end

s = Ring.new(2)
def s.bump = :mine
p [s.steps(3), s.bump]

# behind fast code that left: an exception, a break and a return through the call
class Feed
  def initialize = @seen = []
  def take(x)
    raise ArgumentError, "no #{x}" if x.nil?
    @seen << x
    x
  end
  def each_taken(list)
    list.each { |x| yield take(x) }
    @seen.size
  end
  def first_big(list)
    list.each { |x| return x if take(x) > 2 }
    nil
  end
  def until_nil(list) = list.each { |x| break x if take(x) == 3 }
  def seen = @seen
end
fd = Feed.new
begin
  fd.each_taken([1, nil, 2]) { |x| p x }
rescue ArgumentError => e
  p e.message
end
p [fd.first_big([1, 2, 3, 4]), fd.until_nil([5, 3, 9]), fd.seen]

# run-time accessors (names the program computes), and what replaces one
class Conf
  NAMES = %w[level speed]
  NAMES.each { |n| attr_accessor n.to_sym }
  def initialize
    @level = 1
    @speed = 10
  end
  def total = level + speed
  def raise_level
    self.level = level + 1
  end
  def raw_speed = @speed
end
class LoudConf < Conf
  def level = super * 100
end
c = Conf.new
l = LoudConf.new
p [c.total, c.raise_level, c.total, l.total, l.raise_level, l.total]
begin
  c.level(1)
rescue ArgumentError => e
  p e.class
end
class Conf
  def speed = -1
end
p [c.total, l.total, c.speed, (c.speed = 7), c.raw_speed]
