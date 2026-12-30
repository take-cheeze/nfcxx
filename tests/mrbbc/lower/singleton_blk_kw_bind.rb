class Bus
  def self.on(name, &blk)
    @handlers ||= {}
    @handlers[name] = blk
  end

  def self.emit(name, val, scale: 1)
    @handlers[name].call(val * scale)
  end
end

class Item
  attr_reader :v
  def initialize(v)
    @v = v
  end
end

out = []
Bus.on(:tick) { |x| out << x }
[1, 2].each do |i|
  it = Item.new(i)
  Bus.emit(:tick, it.v, scale: 10)
end
out
