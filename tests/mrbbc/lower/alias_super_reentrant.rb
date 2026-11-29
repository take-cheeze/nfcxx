class AliasReenterBase
  def value(x)
    x + 1
  end
end
class AliasReenterMiddle < AliasReenterBase
  def value(x)
    if x == 0
      yield
    else
      AliasReenterMiddle.new.value(0) { super(x) * 2 }
    end
  end
end
class AliasReenterChild < AliasReenterMiddle
  alias saved value
end
AliasReenterChild.new.saved(3)
