module Countable
  def count_up
    @count = (@count || 0) + 1
  end

  def kind
    "countable"
  end
end

module Named
  def kind
    "named/" + super
  end
end

class Widget
  extend Countable
  def kind
    "widget"
  end
end

class SubWidget < Widget
end

module Util
  extend self
  def twice(x)
    x * 2
  end
end

w = Widget.new
w2 = Widget.new
w.extend(Named)
r = []
r << Widget.count_up << Widget.count_up << SubWidget.count_up
r << w.kind << w2.kind
r << w.is_a?(Named) << w2.is_a?(Named) << Widget.is_a?(Countable) << SubWidget.is_a?(Countable) << w.is_a?(Countable)
r << Util.twice(21)
o = Object.new
o.extend(Countable, Named)
r << o.kind << o.count_up
r << w.extend(Countable).equal?(w)
r
