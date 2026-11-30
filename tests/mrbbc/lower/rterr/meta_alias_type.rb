class MetaAliasType
  def m
    1
  end
  alias_method 1, :m
end
MetaAliasType.new.m
