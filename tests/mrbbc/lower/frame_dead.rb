# FRAME_DEAD (docs/notes/mrbbc-pathb.md): the lowering says where a register of a function's frame dies ((dead R 8 NIL)) and
# that the frame is the function's own between calls ((own "frame")), and the code generator then stores a register only where
# something may read it. Every value that is read later must still be there, also behind a collection (run with
# MRBBC_GC_THRESHOLD=1 too), a call that reads its arguments from the registers, a block that reads a local and a rescue.
class Cell
  attr_accessor :a, :b, :c
  def initialize(a, b, c)
    @a = a
    @b = b
    @c = c
  end

  # temporaries that die at each step; no call on the way that is taken
  def mix(x)
    t = @a + x
    u = @b - x
    v = t * 2 + u
    v += @c if v > 3
    v
  end

  # a temporary that a slow way's call reads: the comparison of a Float goes to the run time with its operands in registers
  def cmp(x)
    if @a < x
      @b + x
    else
      @c - x
    end
  end
end

def build(n, tag)
  a = []
  i = 0
  while i < n
    a << "#{tag}#{i}"
    i += 1
  end
  a
end

# values that live across allocations and those that die before them
def chain(c)
  s = c.mix(1)
  t = build(20, "t")
  u = c.mix(s)
  w = build(20, "w")
  [s, u, t.size + w.size, t[19], w[0]]
end

# a loop whose temporaries are written on each turn, and a local that is live around it
def loop_sum(c, n)
  keep = build(3, "k")
  i = 0
  s = 0
  while i < n
    x = c.mix(i)
    y = x.odd? ? x + i : x - i
    s += y
    i += 1
  end
  [s, keep.join("-")]
end

# a block reads and writes the method's locals: their registers are not the function's alone
def with_block(c)
  total = 0
  last = nil
  [1, 2, 3].each do |x|
    v = c.mix(x)
    total += v
    last = "v#{v}"
  end
  [total, last]
end

# a rescue: the handler reads registers that were written before the raise
def with_rescue(c, x)
  a = c.mix(x)
  b = "b#{a}"
  begin
    raise ArgumentError, "no" if x > 2
    d = c.mix(a)
    [a, b, d]
  rescue ArgumentError => e
    [a, b, e.message]
  end
end

# arguments of a call are read from the registers by the callee
def args(c, x)
  build(2, "g")
  format("%d %d %d %s", c.mix(x), c.cmp(x), c.cmp(x + 0.5).to_i, [c.a, c.b].inspect)
end

c = Cell.new(3, 10, 7)
p c.mix(1), c.mix(-9), c.cmp(1), c.cmp(5), c.cmp(2.5), c.cmp(3.5)
p chain(c)
p loop_sum(c, 20)
p with_block(c)
p with_rescue(c, 1), with_rescue(c, 5)
p args(c, 4)
f = Cell.new(1.5, 2.5, 9)
g = Cell.new(1.5, 2.5, "s")
begin
  p f.mix(1)
  p g.mix(1)
rescue TypeError => e
  p e.class
end
p f.cmp(2), f.cmp(1.0)
