# A class reached through a constant alias: its subclass's override must still dispatch to the override.
class DirectAliasBase
  def v
    3
  end

  def w
    v + 1
  end
end

DirectAliasOther = DirectAliasBase

class DirectAliasSub < DirectAliasOther
  def v
    30
  end
end

[DirectAliasBase.new.w, DirectAliasSub.new.w]
