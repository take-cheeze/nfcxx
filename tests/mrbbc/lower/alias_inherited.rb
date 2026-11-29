class AliasBase
  def value(x)
    x + 1
  end
end
class AliasMiddle < AliasBase
  def value(x)
    super(x) * 2
  end
end
class AliasChild < AliasMiddle
  alias saved value
  def value(x)
    100
  end
end
class AliasBase
  def value(x)
    x + 3
  end
end
[AliasChild.new.saved(4), AliasChild.new.value(4), AliasMiddle.new.value(4)]
