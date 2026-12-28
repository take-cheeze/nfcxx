# Prefix-preserving subclass ivar layouts and flat-slot mrbbc_getiv_f/mrbbc_setiv_f under --no-ic --ivar-slot-hints.
class FlatBase
  def initialize(a, b)
    @a = a
    @b = b
  end

  def sum
    @a + @b
  end

  def bump(d)
    @a += d
  end
end

class FlatSub < FlatBase
  def initialize(a, b, c)
    # Set subclass ivar before super to verify insertion order is preserved even with prefix layout.
    @c = c
    super(a, b)
  end

  def total
    @a + @b + @c
  end

  def set_c(v)
    @c = v
  end
end

b = FlatBase.new(10, 20)
s = FlatSub.new(1, 2, 3)
b.bump(5)
s.bump(10)
s.set_c(30)
frozen_ok = false
s.freeze
begin
  s.set_c(99)
rescue FrozenError
  frozen_ok = true
end
[b.sum, s.sum, s.total, frozen_ok]
