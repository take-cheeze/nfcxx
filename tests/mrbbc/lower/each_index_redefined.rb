# A program class that defines each_index: every each_index call is a send, and an Array's is still the builtin's.
class Grid
  def initialize(n)
    @n = n
  end

  def each_index
    @n.times { |i| yield i * 10 }
    self
  end
end

def walk(x)
  r = []
  x.each_index { |i| r << i }
  r
end

[walk(Grid.new(3)), walk([5, 6])]
