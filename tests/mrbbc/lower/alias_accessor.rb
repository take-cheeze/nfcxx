class AliasAccess
  attr_accessor :value
  alias read value
  alias write= value=
  def +(x)
    @value + x
  end
  alias sum +
end
obj = AliasAccess.new
obj.write = 7
[obj.read, obj.value, obj.sum(3)]
