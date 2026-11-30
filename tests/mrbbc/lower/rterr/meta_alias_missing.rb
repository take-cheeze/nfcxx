class MetaAliasMissing
  def m
    1
  end
  alias_method :n, :missing
end
