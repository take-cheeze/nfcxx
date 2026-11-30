class MetaAlias
  def m(n)
    n * 2
  end
  alias_method :n, :m
  alias_method "o", "m"
end
[MetaAlias.new.__send__(:n, 21), MetaAlias.new.__send__(:o, 21)]
