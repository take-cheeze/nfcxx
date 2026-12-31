# TYPE_FLOW, METHOD_BUILTIN: `method(:[]=)` of an Array leaves type flow on: the Method stores what its callers give it, so the
# Array's elements have no kind (a Float among the Integers), and a method of the program's of the name takes anything (Reg#[]=).
class Reg
  def initialize = @v = 0
  def []=(i, v)
    @v = v
  end
  def v2 = @v * 2
end
class Ram
  def initialize(reg)
    @ram = [1, 2, 3]
    @poke = @ram.method(:[]=)
    @reg = reg.method(:[]=)
  end
  def poke(i, v) = @poke.call(i, v)
  def reg(v) = @reg.call(0, v)
  def sum
    t = 0
    @ram.each { |e| t += e }
    t
  end
end
reg = Reg.new
reg[0] = 4
r = Ram.new(reg)
a = r.sum
r.poke(1, 2.5)
r.reg(1.25)
out = [a, r.sum, reg.v2]
p out
