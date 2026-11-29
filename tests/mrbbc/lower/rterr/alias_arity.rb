class AliasArity
  def value(x)
    x
  end
  alias saved value
end
AliasArity.new.saved
