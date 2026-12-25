# ELEM_FACTS: what the Arrays of the program hold gives the class of an item (or nil); the Arrays that take a value of another
# class, or that a receiver not known writes to, give less.
class Unit
  attr_accessor :hp
  def initialize(hp) = @hp = hp
end

class Other
  attr_accessor :hp
end

class State
  attr_accessor :unit, :mixed, :late, :nums
  def initialize(n)
    @unit = Array.new(n) { Unit.new(1) }
    @mixed = [Unit.new(2), Other.new]
    @nums = [1, 2]
  end
end

def item(s, i) = s.unit[i].hp
def twice(s, i)
  x = s.unit[i]
  x.hp = 2  # (x is no nil after it)
  x.hp
end
def mixed_item(s) = s.mixed[0].hp
def late_item(s) = s.late[0].hp

s = State.new(3)
s.unit << Unit.new(4)
s.late = [Other.new]
s.nums[0] = nil
p item(s, 0), twice(s, 1), mixed_item(s), late_item(s)
