class PoolAccessor
  attr_accessor :"value"
  def initialize
    @value = 3
  end
end
x = PoolAccessor.new
x.value = 7
[x.value, x.__send__(:"value")]
