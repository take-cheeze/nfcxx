# Frozen objects that live over a collection, which the runtime tenures from its sweep: the sweep asks about their class
# and must not make a built-in class there (an allocation in a sweep corrupted the free lists).
class TenuredPoint
  attr_reader :x, :name

  def initialize(x, name)
    @x = x
    @name = name
    freeze
  end
end

keep = []
500.times do |i|
  # the name before the point: the sweep goes by address, and a point is tenured only once what it holds is
  name = "p#{i}".freeze
  keep << TenuredPoint.new(i, name)
end
GC.start
[keep.map { |p| p.x }.inject(0) { |a, b| a + b }, keep.map { |p| p.name }.join.length]
