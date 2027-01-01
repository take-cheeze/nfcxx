# TYPE_FLOW, COMPUTED_SEND_GUARD: a program with computed sends keeps its type flow. The methods a computed send may select
# take any argument (take, op_set, the writer b=), the others keep their parameters' kinds, and the names the facts read at
# the sends that spell them are refused when a computed send selects one: always (instance_variable_set, method, inject,
# initialize, allocate), or when the receiver has no method of the program's of the name (new, require; Cpu#load is the
# program's own and runs).
class Pt
  def initialize(v) = @v = v
  def v = @v
end
class Cpu
  OPS = [[:op_add, 3], [:op_twice], [:op_set, :b, 7], [:take, :sym]]
  def initialize
    @a = 1
    @b = 2
    @log = []
    @pt = Pt.new(5)
  end
  attr_writer :b
  def op_add(n) = @a += n
  def op_twice = @a *= 2
  def op_set(reg, v) = reg == :b ? @b = v : @a = v
  def take(x) = @log << x
  def named(k: 0) = @a + k
  def each_op = OPS.each { |op| send(*op) }
  def run(name, *args) = send(name, *args)
  def one(name, arg) = send(name, arg)
  def pub(name, arg) = public_send(name, arg)
  def under(name) = __send__(name)
  def blk(name) = send(name) { |x| x + 1 }
  def with_block = yield(@a)
  def kw(name) = send(name, k: 4)
  def state = [@a, @b, @log, @pt.v]
  def load(x) = x * 2
  def pt = @pt
end
names = [:take, :b=, :op_twice, :with_block, :named, :load, :push, :+, :v, :new, :require]
c = Cpu.new
c.take(1)
c.each_op
c.run(names[0], "s")
c.one(names[0], 2.5)
c.pub(names[1], "str")
out = [c.state]
out << c.under(names[2])
out << c.blk(names[3])
out << c.kw(names[4])
out << c.run(names[5], 21)
arr = [3, 1, 2]
arr.send(names[6], "x")
out << arr.map { |e| e.to_s }
out << 5.send(names[7], 3)
out << c.pt.send(names[8])
out << c.state
bad = []
[[:instance_variable_set, :@a, "x"], [:method, :take], [:initialize], [:inject, :take], [:allocate], [:require, "x"]].each do |call|
  begin
    c.run(*call)
    bad << :ran
  rescue NotImplementedError => e
    bad << e.message
  end
end
begin
  Cpu.send(names[9])
  bad << :ran
rescue NotImplementedError => e
  bad << e.message
end
begin
  c.one(names[10], "x")
  bad << :ran
rescue NotImplementedError => e
  bad << e.message
end
p out
puts bad
p c.state
