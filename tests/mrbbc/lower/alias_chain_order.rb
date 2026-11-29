def build_aliases
  1
end
class AliasOrderBase
  def value
    7
  end
end
class AliasOrderChild < AliasOrderBase
  alias a value
  alias b a
  alias value b
end
[AliasOrderChild.new.a, AliasOrderChild.new.b, AliasOrderChild.new.value]
