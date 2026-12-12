# An alias makes a second entry of a name: a self call of the aliased name is not bound direct.
class DirectAlias
  def base
    4
  end

  alias other base

  def base2
    other + 1
  end
end

DirectAlias.new.base2
