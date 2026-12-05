# A protected method of a class << self body called from outside: NoMethodError, as CRuby raises it. The pinned mruby does
# not check the visibility of a singleton method; the .want is the runtime's message, in mruby's words for a class
# receiver ("called for Class", as its private instance methods' errors are worded).
class Cfg
  class << self
    protected

    def hidden = 7
  end
end
Cfg.hidden
