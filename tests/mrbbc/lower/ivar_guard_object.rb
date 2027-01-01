# IVAR_DIRECT with the guard's object: where a body's guard fails, its sites read and write the runtime's poison object
# (frozen, every slot unset), so each goes to the runtime's call with the real self, and no site tests the guard again.
# A variable that a Float operator reads sets the site's own pair where the slot holds an unboxed Float. FAST_ENTRY's
# budget is 0 while a body returns: one that leaves for a while, and one that leaves every other time, keep their fast code.
# The program breaks each: a subclass that orders its layout otherwise, a class made at run time, an unset variable, the
# first set of one, a frozen object, a Float where an Integer was, and a body whose fast code always leaves.
class Tank
  def initialize(level, rate)
    @level = level
    @rate = rate
    @ticks = 0
  end
  def flow = @level * @rate
  def drain
    @level = @level - @rate
    @ticks += 1
    @level
  end
  def mix(x) = (@level + x) * 0.5 + @rate
  def note = @note
  def rate=(v)
    @rate = v
  end
  def level=(v)
    @level = v
  end
  def note=(v)
    @note = v
  end
  def run(n)
    i = 0
    acc = 0.0
    while i < n
      acc += flow
      drain
      i += 1
    end
    [acc, @level, @ticks]
  end
  def try_drain
    drain
  rescue FrozenError
    :frozen
  end
end

# its own variable first: Tank's names are in other slots, so Tank's bodies find their guard failed
class Marked < Tank
  def initialize(level, rate)
    @mark = :m
    super
  end
  def mark = @mark
end

def show(t)
  p [t.flow, t.mix(1), t.drain, t.run(3), t.note, (t.note = :n), t.note]
end

show(Tank.new(10, 2))
show(Tank.new(10.5, 0.25))
show(Tank.new(7, 1.5))
show(Marked.new(10, 2))
show(Marked.new(10.5, 0.25))
dyn = Class.new(Tank).new(9, 3)
show(dyn)
p Marked.new(1, 1).mark

[Tank.new(4, 1), Marked.new(4, 1), Class.new(Tank).new(4, 1), Tank.new(4.0, 1.0)].each do |t|
  t.freeze
  p [t.flow, t.try_drain, t.note, t.frozen?]
  begin
    t.note = 1
  rescue FrozenError => e
    p e.class
  end
end

# a variable that changes its kind under the body
t = Tank.new(1, 1)
t.rate = 0.5
p t.run(2)
t.level = nil
begin
  t.flow
rescue NoMethodError => e
  p e.class
end

# the budget: a body whose fast code leaves while a flag is set, then returns again
class Gate
  def initialize
    @open = true
    @n = 0
    @odd = 0
  end
  def pass(x)
    return x.to_s.size unless @open
    @n += 1
    x + 1
  end
  def open=(v)
    @open = v
  end
  def flip(i)
    @odd += i.odd? ? 1 : 0.5
    @odd
  end
  def n = @n
end
g = Gate.new
sum = 0
3.times do |round|
  g.open = round != 1
  i = 0
  while i < 9000
    sum += g.pass(i)
    i += 1
  end
end
p [sum, g.n]
i = 0
i += 1 while g.flip(i) && i < 3000
p [i, g.flip(0)]
never = Gate.new
never.open = false
tot = 0
20000.times { |k| tot += never.pass(k) }
p [tot, never.n]
