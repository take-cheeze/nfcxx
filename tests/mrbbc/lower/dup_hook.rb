class DupTarget
  attr_accessor :x
  def initialize(v)
    @x = v
  end
  def initialize_copy(orig)
    @x = orig.x * 10
  end
  private :initialize_copy
end
a = DupTarget.new(3)
b = a.dup
c = a.clone
[b.x, c.x, b.equal?(a), c.equal?(a)]
