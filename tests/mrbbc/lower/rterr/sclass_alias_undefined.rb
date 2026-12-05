# alias_method in a class << self body of a name with no singleton method: NameError naming the singleton class.
class Cfg
  class << self
    def a = 1
    alias_method :b, :nope
  end
end
