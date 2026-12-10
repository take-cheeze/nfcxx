# SEND_IC_INLINE and ENTER_INLINE: a cached site's hit taken in place, and a method's common call bound in its prologue.
# Each case changes what the site's cell holds: a redefinition (a new method epoch), another receiver at the same site, a
# singleton method on the cached receiver, and an alias of an accessor (its alias owner is pending) before a plain method
# whose super must start from its own class.
class A
  def f(x)
    x + 1
  end

  def g
    :ga
  end

  def k(a, b, c)
    [a, b, c, a + b]
  end
end

class B < A
  attr_reader :v
  alias w v

  def initialize
    @v = 7
  end

  def g
    [:gb, super]
  end
  alias h g
end

r = []
b = B.new
3.times { r << b.f(1) }
3.times do
  r << b.w
  r << b.g
end
3.times { |i| r << b.k(i, 2, 3) }
class A
  def f(x)
    x * 10
  end
end
2.times { r << b.f(2) }
o = A.new
4.times { |i| r << (i.even? ? b : o).f(3) }
def b.f(x)
  -x
end
2.times { r << b.f(4) }
2.times { r << b.h }
r
