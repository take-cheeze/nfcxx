# FE_INLINE: a call of a small method from a body's own code has the method's fast code in place (fe_inline), under the
# caller's IVAR_DIRECT guard where the receiver is the caller's self. RAW_SLOT: the fast code keeps a slot's word as it is
# while the uses are tests of a small integer or of an object. The program breaks each assumption in turn: a variable that
# is unset, nil, a Float, a String or frozen, a subclass with more variables and its own methods, a singleton method, and
# an Array of one item for the multiple assignment (AREF).
class Screen
  attr_reader :out, :clock
  def initialize(n)
    @show = true
    @pixels = Array.new(8) { |i| i * 3 }
    @clock = 0
    @target = n
    @out = []
    @lut = [[10, 20], [30, 40]]
    @hit = false
  end
  def pixel
    if @show
      v = @pixels[@clock % 8]
      v = v + 1 if @hit
    else
      v = @clock & 3
    end
    @out << v
  end
  def tick
    @clock += 1
    @hit = true if @target <= @clock
  end
  def pair
    @a, @b, = @lut[@clock & 1]
    @a
  end
  def both = @a.to_s + ":" + @b.to_s
  def step
    pixel
    tick
    pair
    pixel
    tick
  end
  def run(n)
    i = 0
    while i < n
      step
      i += 1
    end
    [@out, @clock, both]
  end
  def show=(v)
    @show = v
  end
  def set(name, v) = instance_variable_set(name, v)
end

class Wide < Screen
  def initialize(n)
    super
    @extra = 5
  end
  def tick
    @clock += @extra
  end
end

def try
  yield
rescue => e
  e.class
end

s = Screen.new(3)
p s.run(4)
s.show = nil
p s.run(2)
s.show = 1.5                     # a Float kept in the slot is true
p s.run(1)
s.set(:@clock, 2.5)              # a Float where the fast code wants a small integer
p try { s.run(1) }, s.clock
s.set(:@clock, 7)
s.set(:@pixels, nil)             # nil where it wants an Array
p try { s.run(1) }
s.set(:@pixels, "abcdefghij")
p try { s.run(1) }
s.set(:@hit, nil)
s.set(:@target, 1000)
s.set(:@pixels, [1, 2.5, :x, nil, "s", 6, 7, 8])
p s.run(4)
s.set(:@lut, [[1], []])          # one item, and none
p s.run(2)
s.set(:@lut, [7, nil])           # not an Array: the value itself, then nil
p s.run(2)
s.remove_instance_variable(:@hit)
s.remove_instance_variable(:@target)
p try { s.run(1) }
w = Wide.new(100)
p w.run(3)
t = Screen.new(100)
def t.pixel = (@out << :mine)
p t.run(1)
f = Screen.new(100)
f.out.freeze
p try { f.run(1) }, f.clock
g = Screen.new(100).freeze
p try { g.run(1) }, g.clock
u = Screen.allocate              # every variable unset
p try { u.run(1) }, u.clock
0
