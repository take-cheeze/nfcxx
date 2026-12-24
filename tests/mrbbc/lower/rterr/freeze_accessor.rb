class FrozenAccessor
  def inspect
    "frozen"
  end

  attr_accessor :value
end
x = FrozenAccessor.new
x.value = 1
x.freeze
x.value = 2
