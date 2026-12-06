class BlockHolder
  def initialize(&block)
    @block = block
  end

  def run
    @block.call
  end
end

class RunInitializer
  def initialize
    yield
  end
end

def hold(value)
  BlockHolder.new { value }
end

holder = hold('captured')
escaped = RunInitializer.new { break :escaped }
[holder.run, escaped]
