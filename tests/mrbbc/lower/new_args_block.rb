# new with arguments (positional, keyword, both) and a block: initialize takes the block as &blk or yields to it, a
# subclass's initialize passes it on with super, and Array.new(n) with a block keeps its own lowering
class Dest
  attr_reader :id, :path

  def initialize(id:, path:, &available)
    raise ArgumentError, 'needs a block' unless available

    @id = id
    @path = path
    @available = available
  end

  def available?(who) = @available.call(who)
end

class Counter
  def initialize(start)
    @value = yield(start)
  end

  attr_reader :value
end

class Scaled < Counter
  def initialize(start, factor, &blk)
    super(start * factor, &blk)
  end
end

def all
  d = Dest.new(id: :users, path: '/admin') { |who| who == :admin }
  out = [d.id, d.path, d.available?(:admin), d.available?(:anon)]
  out << Counter.new(5) { |v| v + 1 }.value << Scaled.new(2, 10) { |v| v * 3 }.value
  out << (begin
    Dest.new(id: 1, path: 'x')
  rescue ArgumentError => e
    e.message
  end)
  out << Array.new(3) { |i| i * i }
  out
end

all
