class FrozenClass
  def value
    1
  end
end
FrozenClass.freeze
class FrozenClass
  alias saved value
end
nil
