class Point
  attr_accessor :x
  def initialize
    @x = 1
  end
end
a = Point.allocate
b = Point.new
s = String.allocate
[a.class, a.x, b.x, s, a.instance_variables]
