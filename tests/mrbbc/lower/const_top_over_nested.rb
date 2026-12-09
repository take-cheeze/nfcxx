# A top-level constant read names the top-level class, not a nested class of the same last name (Discourse's
# ThemeSettingsManager::Enum beside ::Enum, ThemeSettingsManager::Integer beside the core Integer)
class Enum < Hash
  def initialize(pairs)
    super()
    update(pairs)
  end
end

class Manager
  def initialize(name, default, theme, opts = {})
    @name = name
  end
end

class Setting
  def self.types
    Enum.new(a: 1)
  end
end

class Manager::Enum < Manager
end

class Manager::Integer < Manager
  def self.cast(value)
    value.to_i
  end
end

r = []
r << Enum.new(x: 1).size
r << Setting.types[:a]
r << Manager::Enum.to_s
r << 3.is_a?(Integer)
r << Integer.to_s
r << Manager::Integer.cast('7')
r << Manager::Enum.new('n', 1, nil).class.superclass.to_s
r
