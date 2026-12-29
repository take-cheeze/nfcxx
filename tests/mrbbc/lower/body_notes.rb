# BODY_NOTES: a pass over the whole program that asks one thing of every body (which bodies read a constant, send a name,
# set a constant or an instance variable, make an instance) leaves out the bodies whose notes rule the answer out. Most
# bodies here hold nothing a pass looks for (Filler); the ones that matter are far from what they change, and are still
# seen: a frozen Array's Strings changed through a method's return value in a body that names no constant, and through an
# argument; a constant's name set to two kinds; an instance variable set to another kind outside initialize; a method
# that also returns nil; and an instance that a callee keeps. (body_notes_dyn.rb: the same through a const_get.)
class Filler
  def one(a) = a + 1
  def two(a) = one(a) * 2
  def three(a) = [one(a), two(a)]
  def four(a) = three(a).map { |x| x - 1 }
  def five(a) = four(a).sum
end

class Words
  KEPT = ["a", "b"].freeze          # only read: its Strings may be static
  VIA_RETURN = ["c", "d"].freeze    # a method gives one of its Strings to a body that changes it
  VIA_ARG = ["g", "h"].freeze       # passed to a method that changes its Strings

  def self.kept = KEPT.join("-") + KEPT[0].upcase
  def self.has?(s) = KEPT.include?(s)
  def self.first_of = VIA_RETURN.first
  def self.all = [VIA_RETURN, VIA_ARG]
  def self.pass = Far.new.shout(VIA_ARG)
end

class Far
  def mark = Words.first_of << "!"
  def shout(list) = list.each { |s| s << "." }
end

class Low
  LIMIT = 10
  def self.next = LIMIT + 1
end

class High
  LIMIT = "ten"
  def self.next = LIMIT + "!"
end

class Counter
  def initialize = @n = 0
  def bump = @n += 1
  def label! = @n = "many"
  def n = @n
  def some(flag)
    return nil unless flag
    @n
  end
end

class Point
  attr_reader :x, :y

  def initialize(x, y)
    @x = x
    @y = y
  end
end

class Pen
  def initialize = @kept = []
  def norm(p) = p.x * p.x + p.y * p.y
  def keep(p) = (@kept << p; p.x)
  def near = norm(Point.new(1, 2))
  def far = keep(Point.new(3, 4))
  def kept = @kept.map { |p| [p.x, p.y] }
end

r = [Filler.new.five(3), Words.kept, Words.has?("b"), Words.has?("c")]
Far.new.mark
Words.pass
r << Words.all << Words::KEPT.size << Words::KEPT.frozen?
r << Low.next << High.next
c = Counter.new
r << c.bump << c.some(true) << c.some(false)
c.label!
r << c.n << c.some(true)
pen = Pen.new
r << pen.near << pen.far << pen.far << pen.kept
r
