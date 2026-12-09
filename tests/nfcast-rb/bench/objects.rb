# method-call heavy object code: attribute readers and writers, instance variables, small methods
class Vec
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end
  def add(o) = Vec.new(@x + o.x, @y + o.y)
  def dot(o) = @x * o.x + @y * o.y
end
class Counter
  attr_accessor :count
  def initialize = @count = 0
  def bump(n)
    @count += n
    self
  end
end
c = Counter.new
v = Vec.new(0, 0)
d = Vec.new(1, 2)
i = 0
while i < 150_000
  v = v.add(d)
  c.bump(v.dot(d) & 7)
  i += 1
end
puts v.x, v.y, c.count
