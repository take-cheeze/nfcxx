class FrozenValue
  def initialize
    @x = [1]
  end
  def frozen_self
    freeze
    frozen?
  end
  def values
    @x << 2
  end
end
x = FrozenValue.new
[x.frozen_self, x.frozen?, x.values, FrozenValue.freeze.frozen?, FrozenValue.new.frozen?]
