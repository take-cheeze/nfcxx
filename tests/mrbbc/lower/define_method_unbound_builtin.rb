# define_method(:name, Kernel.instance_method(:respond_to?)) and of a program method's UnboundMethod (ActiveModel's
# respond_to_without_attributes?): the method it stands for is copied, as alias_method does
class Person
  def respond_to?(n, priv = false) = n == :always || super
  define_method(:respond_to_without_attributes?, Kernel.instance_method(:respond_to?))
  def greet(x) = "hi #{x}"
  define_method(:hello, instance_method(:greet))
end
# ActiveRecord::Promise: a BasicObject-like proxy gives its own class / is_a? back with ::Object.instance_method
class Prox
  [:class, :is_a?].each { |m| define_method(m, ::Object.instance_method(m)) }
  def method_missing(*) = :delegated
end
px = Prox.new
p1 = Person.new
[p1.respond_to?(:always), p1.respond_to_without_attributes?(:always), p1.respond_to_without_attributes?(:greet), p1.hello("z"), px.class, px.is_a?(Prox), px.is_a?(String)]
