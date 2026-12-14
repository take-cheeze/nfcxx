class Box
  def initialize(v)
    @v = v
  end

  def twice(k)
    @v * k * 2
  end
end

b = Box.new(5)
b.twice(3) + Box.new(1).twice(4)
