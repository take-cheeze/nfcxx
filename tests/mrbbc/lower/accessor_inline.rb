# Accessors inlined at their call sites (emit_accessor_inline): the instance variable through the site's own cache, as
# miura1729/mruby's JIT inlines accessor-like methods. One site sees several receivers and classes, an unset variable, an
# alias, a subclass's override, a redefinition after the cache is filled, and writers' values.
class Pt
  attr_reader :x, :y, :z
  attr_writer :x
  attr_accessor :w
  alias_method :xx, :x
  def initialize(x, y)
    @x = x
    @y = y
  end

  def len2
    x * x + y * y
  end
end

class Pt3 < Pt
  def y
    @y * 10
  end
end

class Other
  attr_reader :x
  def initialize
    @x = :other
  end
end

def read_all(objs)
  objs.map { |o| o.x }
end

r = []
a = Pt.new(3, 4)
b = Pt.new(5, 12)
c = Pt3.new(1, 2)
r << a.len2 << b.len2 << c.len2 << a.z << a.xx
r << (a.x = 7) << a.x << a.len2 << (a.w = :w) << a.w << b.w
r << read_all([a, b, c, Other.new, a, Other.new])
i = 0
s = 0
while i < 50
  a.x = i
  s += a.x + b.y
  i += 1
end
r << s
class Pt
  def x
    -@x
  end
end
r << a.x << read_all([a, c, Other.new]) << a.len2
r
