# a call in a `class << self` body that names a method of Module (a gem's class macro): self is the singleton class
class Module
  def macro_flag(x); [singleton_class?, x]; end
end
class Foo
  class << self
    FLAG = macro_flag(:a)
    def flag; FLAG; end
  end
end
Foo.flag
