# TYPE_FLOW, INIT_HELPERS: the variables an initialize sets through the methods it calls on self, and the programs where a
# variable is read before it is set after all
class Pt
  def initialize(n) = @n = n
  def tag = @n
end
$seen = []
# set by a helper, with a literal option that skips an arm; the helper runs again later with the arm
class Dev
  def initialize(bus)
    @bus = bus
    @base = 40
    reset(mapping: false)
    finish
  end
  def reset(opt = {})
    if opt.fetch(:mapping, true)
      @bus << self
    end
    @regs = [1, 2, 3]
    @count = (@early ? 8 : 2) * 4
    @pt = Pt.new(@base + 2)
    update
    @late = 5
  end
  def update
    3.times { |i| @regs[i] = @regs[i] + @count }
    $seen << @late.inspect  # nil the first time
  end
  def finish = @sum = @regs.sum + @late
  def peek = @late + @pt.tag
  def go = [@count + 1, @pt.tag, @late * 2, @sum, @regs]
  def regs = @regs
end
bus = []
d = Dev.new(bus)
out = [d.go, bus.size]
d.reset
out << d.go << bus.size << bus[0].peek << $seen.dup
# a subclass with another helper of the name: the variable stays unset
class Dev2 < Dev
  def update = @regs = nil
  def finish = @sum = @late.to_s
end
d2 = Dev2.new([])
out << [d2.regs.inspect, (d2.go rescue "no go")]
# a helper that hands self on before the variable is set
class Leak
  def initialize
    @a = 1
    register
    @b = 2
  end
  def register = $seen << probe(self)
  def probe(o) = o.b_or_nil
  def b_or_nil = @b.nil? ? "unset" : @b + 1
end
out << Leak.new.b_or_nil << $seen.last
# a block that is kept and run later, and one that runs at once
class Blk
  def initialize
    @n = 10
    keep
    @m = 20
    [1, 2].each { |i| @n += i + @m }
  end
  def keep = $kept = -> { @m.nil? ? -1 : @m }
  def go = @n + @m
end
k = Blk.new
out << k.go << $kept.call
# a store that a rescue skips
class Resc
  def initialize(p)
    begin
      @p = p.tag
      @q = Pt.new(7)
    rescue NoMethodError
      @r = 1
    end
  end
  def go = @q.nil? ? "none" : @q.tag
end
out << Resc.new(Pt.new(1)).go << Resc.new(nil).go
# an initialize of a module between the class and its superclass
module Mid
  def initialize(v) = @mid = v
end
class Base
  def initialize(v) = @p = Pt.new(v)
end
class Top < Base
  include Mid
  def initialize(v)
    super(v)
    @t = 1
  end
  def go = @p.nil? ? "no p" : @p.tag
end
out << Top.new(3).go
# a helper that calls itself, and one with a rescue
class Rec
  def initialize
    @d = 0
    down(3)
    @e = guarded
    @f = 9
  end
  def down(n)
    @d += n
    down(n - 1) if n > 0
    @g = n
  end
  def guarded
    raise ArgumentError, "x"
  rescue ArgumentError
    @f.nil? ? 100 : @f
  end
  def go = [@d, @e, @f, @g]
end
out << Rec.new.go
# the typed path: every variable is set through the helper, which no other class has another of
class Chip
  def initialize(n)
    @n = n
    reset(hard: false)
  end
  def reset(opt = {})
    $seen << self if opt.fetch(:hard, true)
    @a = 1
    @b = @a + @n
    step
    @c = [@a, @b]
  end
  def step = @a += @b
  def go = @a * 2 + @b + @c.size
end
c = Chip.new(3)
out << c.go
n = $seen.size
c.reset
out << c.go << $seen.size - n
out
