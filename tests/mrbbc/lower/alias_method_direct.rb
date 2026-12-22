# alias_method of two literal names is an ALIAS: a name it does not make is still bound direct, the one it makes is not, and a
# subclass's def of either name is found.
class AliasBase
  def base
    4
  end

  def plain
    10
  end
  alias_method :other, :base

  def sum
    base + other + plain
  end
end

class AliasSub < AliasBase
  def other
    100
  end
end

class AliasAgain
  def plain
    1
  end

  def old_plain
    2
  end
  alias_method :plain, :old_plain

  def get
    plain
  end
end

[AliasBase.new.sum, AliasSub.new.sum, AliasAgain.new.get]
