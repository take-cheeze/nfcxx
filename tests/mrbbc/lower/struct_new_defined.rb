# Struct.new with a block, Class.new and Module.new in a program that also defines a method named `new` (an instance method
# of another class, or a class method of one): no method answers the call on Struct, so the builtin does
class Factory
  def new(x) = [:made, x]
  def self.new(*a) = [:factory, a.size]
end
module Holder
  private
  Pending = Struct.new(:name, :type) do
    def apply = [name, type]
  end
end
c = Class.new { def hi = 1 }
m = Module.new
[Holder::Pending.new(:a, :b).apply, c.new.hi, m.class, Factory.new(1, 2), Factory.allocate.new(5)]
