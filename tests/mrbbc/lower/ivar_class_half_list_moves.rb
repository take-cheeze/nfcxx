# The class half of an instance variable site (the slot a class keeps the variable in) holds while other objects' variable
# lists grow and move, which drops only the sites' own hits. One reading site and one writing site see objects of a class,
# of a subclass, of a class with another layout, objects that got the variable late (on their list), a variable removed
# and set again, a frozen object, and classes made and dropped around a collection; class-level variables are read while
# lists move and after one is removed.
class IkA
  def initialize(x) = (@x = x; @y = x * 2)
  def x = @x
  def x=(v)
    @x = v
  end
  def sum = @x.to_i + @y.to_i
end
class IkB < IkA
  def initialize(x) = (super; @z = x * 3)
  def z = @z
end
class IkC
  def initialize(x) = (@w = 0; @v = 1; @x = x)
  def x = @x
  def x=(v)
    @x = v
  end
end
class IkLate
  def x = @x
  def x=(v)
    @x = v
  end
end
class IkHold
  @count = 0
  @label = "hold"
  def self.bump = (@count += 1)
  def self.label = @label
  def self.drop = remove_instance_variable(:@label)
  def self.relabel(v) = (@label = v)
end
def ik_read(o) = o.x
def ik_write(o, v) = (o.x = v)
def ik_grow(o, n, round) = n.times { |i| o.instance_variable_set("@g#{round}_#{i}", i) }
out = []
objs = [IkA.new(1), IkB.new(2), IkC.new(3), IkLate.new, IkA.new(4), IkB.new(5)]
bags = [Object.new, IkLate.new, IkA.new(9)]
6.times do |round|
  objs.each_with_index do |o, i|
    out << ik_read(o)
    bags.each { |b| ik_grow(b, 3, round * 10 + i) }
    out << IkHold.bump << IkHold.label
    ik_write(o, round * 100 + i) unless o.frozen?
    bags.each { |b| ik_grow(b, 2, round * 10 + i + 5) }
    out << ik_read(o) << (o.respond_to?(:sum) ? o.sum : nil)
  end
  case round
  when 0
    objs[0].remove_instance_variable(:@x)
    out << ik_read(objs[0]) << objs[0].instance_variables.inspect
  when 1
    objs[4].freeze
    out << (begin; ik_write(objs[4], -1); rescue => e; e.class; end)
    out << IkHold.drop << IkHold.label
  when 2
    IkHold.relabel("again")
    klass = Class.new(IkA) { def x = @x.to_s + "!" }
    tmp = klass.new(7)
    out << ik_read(tmp) << tmp.sum
    tmp = nil
    klass = nil
    GC.start
    other = Class.new { def initialize = (@q = 1; @x = :other); def x = @x }
    out << ik_read(other.new)
  when 3
    objs[3].instance_variable_set(:@x, :late)
    bags[1].x = :bag
    out << ik_read(bags[1]) << bags[1].instance_variables.size
  when 4
    GC.start
  end
end
out << bags.map { |b| b.instance_variables.size }
out.inspect
