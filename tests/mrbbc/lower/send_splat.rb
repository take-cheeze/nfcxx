class CPU
  DISPATCH = [[:op_add, :imm], [:op_nop], [:op_store, :mem, 7], [:op_sum]]

  def initialize
    @acc = 0
    @log = []
  end
  attr_reader :acc, :log

  def op_add(mode)
    @acc += mode == :imm ? 1 : 2
    @log << "add"
  end

  def op_nop
    @log << "nop"
  end

  def op_store(where, val)
    @log << "#{where}=#{val}"
  end

  def op_sum(*xs)
    @log << xs.size
  end

  def step(i)
    send(*DISPATCH[i])
  end

  def run_with(name, *args)
    __send__(name, *args)
  end

  private

  def secret(a, b)
    a + b
  end
end

class Point
  def initialize(x, y, z = 0)
    @x = x
    @y = y
    @z = z
  end

  def to_a
    [@x, @y, @z]
  end
end

class Pair
  def initialize(*all)
    @all = all
  end
  attr_reader :all
end

cpu = CPU.new
4.times { |i| cpu.step(i) }
cpu.run_with(:op_sum, 1, 2, 3)
cpu.run_with(:op_add, :mem)
args = [:secret, 4, 5]
r = [cpu.acc, cpu.log, cpu.send(*args)]
spec = [2, 3]
r << Point.new(*spec).to_a << Point.new(1, *[2]).to_a << Point.new(*spec, 9).to_a
r << Pair.new(*[]).all << Pair.new(0, *spec).all
acc = [:acc]
plus = [:+, 3]
size = [:size]
insp = ["inspect"]
r << cpu.public_send(*acc)
r << 5.send(*plus) << [1, 2].send(*size) << "x".send(*insp)
r
