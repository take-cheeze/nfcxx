class Bare < BasicObject
  def initialize(x) = @x = x
  def x = @x
  def boom = ::Kernel.raise(::ArgumentError, "bad #{@x}")
  def double = @x * 2
end
class Sub < Bare
  def initialize(x) = super(x + 1)
  def name = ::Kernel.format("%s-%d", "sub", @x)
end
out = []
out << Bare.instance_methods(false).size << Bare.instance_methods(false).include?(:double)
out << BasicObject.instance_methods.sort
out << Sub.ancestors
out << Sub.superclass.superclass
out << Sub.new(1).name
out << Sub.new(1).double
b = Bare.new(3)
begin
  b.inspect
rescue ::NoMethodError => e
  out << e.class
end
begin
  b.boom
rescue ::ArgumentError => e
  out << e.message
end
out << (b == b)
out << (b != b)
out << (!b)
out << b.instance_eval { @x + 1 }
out << b.instance_exec(5) { |n| @x + n }
out << b.__send__(:x)
b1 = Bare.new(1)
b2 = Bare.new(1)
out << (b1.__id__ == b2.__id__)
out << ::BasicObject.superclass
out << (Bare <= BasicObject)
out << (Bare < ::Object)
out << Bare.instance_method(:x).class
out
