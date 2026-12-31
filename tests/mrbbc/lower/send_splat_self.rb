# SPLAT_SELF, ARYCAT_ARG_INLINE: `send(*TABLE[i])` of a name alone runs the method on the receiver's own register, and
# the splatted Array's word moves in place. The method never sees the Array: it may change the table, the entry and
# itself, allocate, raise and send again. What takes the general way: no Array (nil, a to_a), an Array of a subclass,
# a frozen one, an empty one, a Hash at the end (keywords), a name before the splat, a block, and a method that is
# defined again, taken by a singleton method or made private between two calls.
class Machine
  TABLE = [[:nop], [:grow], [:swap], [:boom], [:again, 1], [:join, "a", "b"], [:kw, { k: 1 }], [:me]]
  attr_reader :log
  def initialize
    @log = []
    @n = 0
  end
  def nop = @log << :nop
  def grow
    junk = (0...200).map { |i| "s#{i}" }
    @n += junk.size
    @n
  end
  def swap
    TABLE[2] = [:nop]
    TABLE[0].unshift(:grow)
    TABLE[0].pop
    :swapped
  end
  def boom = raise(ArgumentError, "boom #{@n}")
  def again(k) = k > 3 ? [k] : step(4, k) + [k]
  def join(a, b)
    TABLE[5][1] = "changed"
    garbage = (0...50).map { |i| [i, a] }
    "#{a}#{b}#{garbage.size}"
  end
  def kw(h = nil, k: 0) = [h, k]
  def me = self
  def step(i, bump = nil)
    return send(*TABLE[i]) unless bump
    e = TABLE[i].dup
    e[1] = bump + 1
    send(*e)
  end
  def with_block(i) = send(*TABLE[i]) { |x| x * 2 }
  def named(x) = send(:join, *x)
  def any(x) = send(*x)
end
class Names < Array; end
class Listy
  def to_a = [:nop]
end
m = Machine.new
out = []
3.times { out << m.step(0).size << m.step(1) }
out << m.step(7).equal?(m)
out << m.step(2) << m.step(2).last << m.step(0) << Machine::TABLE[0]
out << (m.step(3) rescue $!.message) << (m.step(3) rescue $!.class)
out << m.step(4) << m.step(5) << m.step(5) << m.step(6)
p out
p m.with_block(7).equal?(m), m.named(["x", "y"]), m.named(Names.new(["p", "q"]))
p m.any(Names.new([:grow])), m.any([:grow].freeze), m.any(Listy.new).last
p (m.any([]) rescue $!.class), (m.any(nil) rescue $!.class), (m.any([:none]) rescue $!.class)
p (m.any([:grow, 1]) rescue $!.class)
class Machine
  def grow = :regrown
end
p m.any([:grow]), m.step(0)
other = Machine.new
def other.grow = :single
p other.any([:grow]), m.any([:grow]), other.step(7).equal?(other)
class Machine
  private :me
end
p m.step(7).equal?(m), (m.public_send(*[:me]) rescue $!.class)
0
