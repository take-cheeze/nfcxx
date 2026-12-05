# An instance variable of a class << self body is the singleton class's own, not the class's: refused.
class Cfg
  class << self
    @count = 0
    def count = 1
  end
end
Cfg.count
