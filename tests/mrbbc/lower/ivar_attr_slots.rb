# Attribute readers and writers (attr_reader, attr_writer, attr_accessor) read and set their instance variable at the slot of
# their owner class's layout under --ivar-slot-hints (ivar_attr_slots.flags). The runtime checks the name at that slot, so an
# instance of a subclass (a layout of its own, with the names it sets first) takes the lookup and gets the same values. A
# module's accessor (Named#label) has no layout and keeps the lookup. Values not set are nil, removed ones too, and a frozen
# instance's writer raises FrozenError.
module Named
  attr_accessor :label
end

class Shape
  include Named
  attr_accessor :w, :h
  attr_reader :area_seen

  def initialize(w, h)
    @h = h
    @w = w
  end

  def area = (@area_seen = w * h)
end

class Square < Shape
  attr_accessor :tag

  def initialize(s)
    @tag = :sq
    super(s, s)
  end

  def tag_value = @tag
end

class Blob
  attr_reader :x
  def initialize = (@y = 1; @x = 2)
  def x_later = (@x = :late; x)
end

labelled = Shape.new(5, 6)
labelled.label = :lbl
shapes = [Shape.new(2, 3), Square.new(4), labelled]
s = shapes[0]
s.w = 7
s.h = nil
sq = shapes[1]
sq.tag = :other
sq.w = 9
sq.area_seen
blob = Blob.new
blob.x_later
objs = (0...40).map { |i| i.even? ? Shape.new(i, i + 1) : Square.new(i) }
objs.each_with_index { |o, i| o.label = i if i % 3 == 0 }
objs[5].remove_instance_variable(:@h)
frozen = Shape.new(1, 1).freeze
err = begin
  frozen.w = 2
  :none
rescue FrozenError
  :frozen
end
copy = s.dup
copy.w = :copied
res = [
  [s.w, s.h, s.label, s.area_seen],
  [sq.w, sq.h, sq.tag, sq.tag_value, sq.area_seen],
  shapes.map { |o| [o.w, o.h, o.label] },
  [blob.x, blob.instance_variable_get(:@y)],
  objs.map { |o| [o.w, o.h, o.label, o.is_a?(Square) ? o.tag_value : o.area_seen] }.flatten.compact.size,
  objs[5].w, objs[5].h, objs[6].label,
  err, frozen.w, [copy.w, s.w],
  objs.count { |o| o.respond_to?(:tag) }
]
res
