# define_method(:name, Kernel.instance_method(:respond_to?)) and of a program method's UnboundMethod (ActiveModel's
# respond_to_without_attributes?): the method it stands for is copied, as alias_method does
class Person
  def respond_to?(n, priv = false) = n == :always || super
  define_method(:respond_to_without_attributes?, Kernel.instance_method(:respond_to?))
  def greet(x) = "hi #{x}"
  define_method(:hello, instance_method(:greet))
end
p1 = Person.new
[p1.respond_to?(:always), p1.respond_to_without_attributes?(:always), p1.respond_to_without_attributes?(:greet), p1.hello("z")]
