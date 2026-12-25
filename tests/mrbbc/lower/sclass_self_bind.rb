# A method of a `class << self` in a class's or a module's own body is that class's or module's own, as `def self.name` is: a
# send to the constant calls it with no lookup. Not when the body makes one private, and not a `class << other`.
module Tool
  @on = false
  class << self
    def on? = @on
    def on! = @on = true
    def add(a, b = 1) = a + b
    attr_reader :count
  end
  def self.plain = :plain
end
module Hidden
  class << self
    def open = secret + 1
    private
    def secret = 41
    public
    def shown = secret + 2
  end
end
module Named
  class << self
    def a = 1
    def b = a + 1
    private :a
  end
end
class Base
  class << self
    def make = new
    def kind = :base
  end
  def kind = self.class.kind
end
class Sub < Base
  class << self
    def kind = :sub
  end
end
class Twice
  class << self
    def v = 1
  end
  class << self
    def v = 2
  end
end
other = Object.new
class << other
  def on? = :other
end
class Use
  def go(o)
    out = [Tool.on?, Tool.add(1), Tool.add(1, 2), Tool.plain, Tool.count]
    Tool.on!
    out << Tool.on? << Hidden.open << Hidden.shown << Named.b << Base.make.kind << Sub.make.kind << Sub.kind << Twice.v << o.on?
    out
  end
end
Use.new.go(other)
