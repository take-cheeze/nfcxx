# A class's own alias_method: its names are not the ones it is called with, so no name is bound direct.
class OwnAlias
  def self.alias_method(fresh, old)
    define_method(:target) { [fresh, old] }
  end

  def target
    :first
  end
  alias_method :unused, :target

  def get
    target
  end
end

OwnAlias.new.get
