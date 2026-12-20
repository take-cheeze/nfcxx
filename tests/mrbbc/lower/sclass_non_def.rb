# a call that is no def in a class << self body (a Kernel function: self does not matter)
class Cfg
  class << self
    def a
      1
    end
    puts "in the singleton body"
  end
end
Cfg.a
