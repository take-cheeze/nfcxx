class FrozenAccessor
  attr_accessor :value
end
x = FrozenAccessor.new
x.value = 1
x.freeze
x.value = 2
