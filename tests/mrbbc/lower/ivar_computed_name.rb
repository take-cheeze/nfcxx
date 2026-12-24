# instance_variable_get, _set, _defined? and remove_instance_variable of a computed name in a program that lists no instance variables
class A
  attr_reader :foo
  def initialize; @foo = 3; @bar = 4; end
  def get(n) = instance_variable_get("@#{n}")
  def set(n, v) = instance_variable_set("@#{n}", v)
  def has(n) = instance_variable_defined?("@#{n}")
  def bar = @bar
end
a = A.new
a.set("foo", 9)
r = [a.get("foo"), a.get("bar"), a.foo, a.has("bar"), a.has("baz"), a.get(:foo), a.get("baz")]
a.set("baz", 1)
r << a.get("baz") << a.send(:instance_variable_get, "@fo" + "o") << a.remove_instance_variable("@b" + "ar") << a.bar << a.has("bar")
r
