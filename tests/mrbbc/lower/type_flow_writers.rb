# TYPE_FLOW: a store that is no instance's leaves the instances' variable of the name its kind (a module's own, a class's
# own); an attr_writer anyone may call gives its own class's variable any kind, no other class's.
module Registry
  @state = :module_state
  class << self
    attr_accessor :state
    def reset = @state = "reset"
  end
  def self.load(x) = @value = x
  def self.value = @value
end
class Machine
  @state = [:class_level]
  def self.state = @state
  def initialize
    @state = 1
    @value = 2
  end
  def step = @state += @value
  def state = @state
end
class Open
  attr_writer :state
  def initialize = @state = 0
  def state = @state
  def add = @state + 1
end
class Named
  def initialize = @size = 3
  def size = @size
  def size=(v)
    @size = v
  end
  def half = @size / 2
end
m = Machine.new
m.step
Registry.load("x")
Registry.reset
o = Open.new
out = [m.state, Machine.state, Registry.state, Registry.value, o.add]
o.state = 1.5
out << o.add
o.send(:state=, "s") if false
n = Named.new
n.size = 9.0
out << n.half << n.size
out
