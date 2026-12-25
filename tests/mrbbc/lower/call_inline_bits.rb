# CALL_INLINE: a straight-line method of bit operators and constants is inlined at its direct-bound call: the operators are the
# runtime's own on an Integer, and take the send they are on any other value.
class Bits
  SHIFT = 18
  MASK = 15
  F_ON = 4
  NAMES = [:a, :b, :c].freeze
  attr_accessor :bits, :tick
  def initialize(bits, tick)
    @bits = bits
    @tick = tick
  end
  def direction = (@bits >> SHIFT) & MASK
  def move_count = @tick & 63
  def timer = @tick >> 18
  def on? = @bits & F_ON != 0
  def mixed = (@bits | 3) ^ (@tick % 7)
  def name = NAMES[@tick & 1]
  def with(o) = @bits | o
  def cmp(o) = @bits <=> o
  def pow = @tick ** 2
end
class Use
  def read(b)
    out = []
    d = b.direction
    m = b.move_count
    t = b.timer
    o = b.on?
    x = b.mixed
    n = b.name
    w = b.with(8)
    c = b.cmp(1)
    pw = b.pow
    out << d << m << t << o << x << n << w << c << pw
  end
  def odd(b)
    out = []
    b.bits = 1 << 70
    out << b.direction << b.on? << b.mixed
    b.bits = [1, 2, 3]
    out << b.with([3, 4])
    b.bits = 2.5
    out << begin
      b.direction
    rescue NoMethodError => e
      e.class
    end
    b.tick = nil
    out << begin
      b.move_count
    rescue NoMethodError => e
      :none
    end
    out
  end
end
u = Use.new
b = Bits.new((9 << 18) | 4 | 1, (5 << 18) | 70)
out = [u.read(b), u.odd(Bits.new(0, 3))]
out
