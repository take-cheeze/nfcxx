class MetaAliasCount
  def m
    1
  end
  alias_method :n
end
MetaAliasCount.new.m
