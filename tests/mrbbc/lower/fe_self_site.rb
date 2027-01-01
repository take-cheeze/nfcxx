# FE_SELF_SITE: a small method's fast code in place at a call on self (FE_INLINE) makes no test of its receiver's class and
# slot count, where the body's own guard (IVAR_DIRECT) has tested that object: the call's form says the receiver is the
# body's self. What the program does to it: a body without a loop (its sites test their bit of the body's word) and one
# with a loop (they test the guard's bool), a block of the method, a subclass that orders its own layout and overrides a
# callee, a block given another self (instance_exec) of a class with methods of the same names, a frozen receiver, an
# unset variable, a Float in a slot, and a receiver whose callee reads more slots than the caller's own code.
class Counter
  def initialize(step)
    @n = 0
    @step = step
    @on = true
  end
  attr_reader :n

  def on? = @on ? 1 : 0
  def step = @step
  def bump
    @n += @step
  end
  def peek = @log
  def far = @z9

  # no loop: the sites' budgets are one word
  def tick(i)
    r = on? + (@on ? 0 : 2)
    bump
    r += step
    r += 1 if peek
    r + i
  end

  # a loop: no word
  def run(k)
    s = 0
    i = 0
    while i < k
      s += on? + step + (@n ? 0 : 1)
      bump
      i += 1
    end
    s
  end

  # a block of the method runs with the method's self, unless it is given another
  def each_tick(k)
    s = 0
    k.times do |i|
      s += on? + (@log ? 1 : 0)
      bump
      s += step + i
    end
    s
  end
  def blk = Proc.new { bump; on? + step + (@n ? 0 : 1) }
  def far_tick = (far ? 1 : 0) + on? + (@on ? 0 : 4)
  def off! = (@on = false; self)
  def log!(v) = (@log = v; self)
  def z!(v) = (@z1 = v; @z2 = v; @z3 = v; @z4 = v; @z5 = v; @z6 = v; @z7 = v; @z8 = v; @z9 = v; self)
end

class Late < Counter
  def initialize(step)
    @extra = :x
    super
    @tail = 1
  end
  def step = @step * 2
  def tail = [@extra, @tail]
end

class Other
  def initialize
    @k = 5
    @n = 100
  end
  attr_reader :n
  def bump = (@n += 1)
  def on? = 7
  def step = @k
end

def drive(c, k)
  sum = 0
  k.times { |i| sum += c.tick(i) }
  [sum, c.run(k), c.each_tick(k), c.n, c.far_tick]
end

p drive(Counter.new(1), 1500)
p drive(Counter.new(3).off!, 1500)
p drive(Counter.new(2).log!(:l), 1500)
p drive(Counter.new(2).z!(4), 1500)
p drive(Counter.new(0.5), 1500)
l = Late.new(2)
p drive(l, 1500), l.tail

c = Counter.new(4)
o = Other.new
b = c.blk
p [b.call, c.n, o.instance_exec(&b), o.n, c.n, b.call, c.n]
out = 0
600.times { out += o.instance_exec(&b) + b.call }
p [out, o.n, c.n]

f = Counter.new(1).freeze
begin
  f.tick(1)
rescue FrozenError => e
  p e.class
end
p [f.on?, f.step, f.peek, f.far_tick, f.n]
begin
  f.each_tick(2)
rescue FrozenError => e
  p e.class
end
f.n
