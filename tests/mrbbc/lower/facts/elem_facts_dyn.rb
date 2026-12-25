# ELEM_FACTS: a write through a receiver that is not known counts for every Array.
class Unit
  attr_accessor :hp
  def initialize(hp) = @hp = hp
end

class State
  attr_accessor :unit
  def initialize = @unit = [Unit.new(2)]
end

def item(s) = s.unit[0].hp

s = State.new
[s.unit].each { |x| x[0] = 7 }
p s.unit
p item(State.new)
