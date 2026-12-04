# Method objects (Kernel#method): instance, singleton, top-level and core-receiver methods, called with call, [] and .(),
# kept in arrays (the shape of optcarrot's CPU fetch and store tables), passed as a block, and their arity, owner, name and
# receiver. The reference is CRuby (method_objects.want): the pinned mruby has no mruby-method gem.
class Bus
  def initialize
    @ram = [0] * 8
    @log = []
    @fetch = []
    @store = []
  end

  def peek_ram(addr) = @ram[addr]
  def poke_ram(addr, data) = @ram[addr] = data
  def peek_io(addr) = addr * 100
  def poke_io(addr, data)
    @log << [addr, data]
  end
  def self.poke_nop(_addr, _data) = nil
  def stamp = :stamp

  def map(range, peek, poke)
    range.each do |a|
      @fetch[a] = peek
      @store[a] = poke
    end
  end

  def setup
    map(0..3, method(:peek_ram), method(:poke_ram))
    map(4..5, method(:peek_io), method(:poke_io))
    map(6..7, @ram.method(:[]), Bus.method(:poke_nop))
  end

  def run
    (0..7).each { |a| @store[a][a, a + 10] }
    out = (0..7).map { |a| @fetch[a][a] }
    [out, @log, @ram]
  end
end

def twice(x) = x * 2
def add3(a, b, c = 0) = a + b + c

bus = Bus.new
bus.setup
r = bus.run

ary = [1, 2, 3]
set = ary.method(:[]=)
set.call(0, :a)
set[2, :c]
get = ary.method(:[])
h = { k: 1 }
hset = h.method(:[]=)
hset.(:j, 2)

m = method(:twice)
calls = [m.call(4), m[5], m.(6), [1, 2].map(&m), [3].map(&method(:twice))]
zero = bus.method(:stamp)
arities = [m.arity, method(:add3).arity, zero.arity, set.arity, get.arity, h.method(:[]).arity]
meta = [m.name, zero.owner, zero.receiver.equal?(bus), get.owner, m.owner, zero.to_proc.call, method("twice").call(1)]
a3 = method(:add3)
kinds = [m.class, m.is_a?(Method), m.is_a?(Proc)]
[r, ary, get[1], get[0, 2], h, calls, zero.call, zero[], zero.(), arities, meta, a3.call(1, 2), a3[1, 2, 3], kinds]
