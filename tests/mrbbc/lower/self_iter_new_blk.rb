class IterSelf < Hash
  def keys_doubled
    map { |k, v| [k, v * 2] }
  end
  def even_vals
    select { |_k, v| v % 2 == 0 }
  end
end

class BlkCtor
  attr_reader :v
  def initialize(x)
    @v = yield(x)
  end
  def self.build(x)
    new(x) { |n| n + 10 }
  end
end

h = IterSelf.new
h[:a] = 1
h[:b] = 2
[h.keys_doubled, h.even_vals, BlkCtor.build(5).v]
