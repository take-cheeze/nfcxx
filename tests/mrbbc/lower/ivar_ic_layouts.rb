# One instance variable site over many objects: the slot the last one had is tried first, and holds only where the object's own
# class has the name there.
module HoldsValue
  def value
    @value
  end

  def value=(v)
    @value = v
  end
end

class First
  include HoldsValue

  def initialize(v)
    @value = v
  end
end

class Later
  include HoldsValue

  def initialize(v)
    @a = :a
    @b = :b
    @value = v
  end

  def rest
    [@a, @b]
  end
end

class Unset
  include HoldsValue

  def initialize
    @a = 1
  end
end

class LaterSub < Later
  def initialize(v)
    @z = 0
    super
  end
end

objs = []
3.times { |i| objs << First.new(i) << Later.new(i + 10) << Unset.new << LaterSub.new(i + 20) << First.new(1.5 * i) }
seen = objs.map(&:value)
objs.each_with_index { |o, i| o.value = i.odd? ? i : i * 0.5 }
after = objs.map { |o| o.value }
frozen = First.new(1).freeze
err = begin
  [First.new(0), frozen].each { |o| o.value = 9 }
  :none
rescue => e
  e.class
end
[seen, after, objs[1].rest, objs[2].value, err, frozen.value]
