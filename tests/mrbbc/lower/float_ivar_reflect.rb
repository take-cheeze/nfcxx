# Instance variables that hold an unboxed Float (set from an operator's result), read by reflection
class P
  def initialize(x, y)
    @x = x
    @y = y
  end
  def move(d)
    @x = @x + d
    @y = @y * d
    self
  end
end
r = []
p1 = P.new(1.5, 2.5).move(0.5)
v = p1.instance_variable_get(:@x)
r << v << v.equal?(p1.instance_variable_get(:@x)) << p1.instance_variable_get(:@y)
r << p1.instance_variable_defined?(:@y) << p1.remove_instance_variable(:@y) << p1.instance_variable_defined?(:@y)
p2 = P.new(0.5 * 3, 1.0 / 4)
r << p2.instance_variable_get(:@x) << p2.dup.instance_variable_get(:@y)
p3 = P.new(2.0 + 1, 3.0).move(1.0)
p3.instance_variable_set(:@x, 9)
r << p3.instance_variable_get(:@x) << p3.move(2.0).instance_variable_get(:@x)
r
