class AliasBlockBase
  def value(x)
    x + 1
  end
end
class AliasBlockMiddle < AliasBlockBase
  def value(x)
    [x].map { |n| super(n) * 2 }.first
  end
end
class AliasBlockChild < AliasBlockMiddle
  alias saved value
end
[AliasBlockChild.new.saved(3), AliasBlockMiddle.new.value(3)]
