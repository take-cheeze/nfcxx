# `class Struct; def as_json ...` (ActiveSupport's core_ext/object/json.rb): the methods of the reopened core class reach every Struct
class Struct
  def as_json(options = nil) = to_h.map { |k, v| [k.to_s, v] }.to_h
  def total = to_h.values.sum
end
Point = Struct.new(:x, :y)
Pair = Struct.new(:a, :b) do
  def sum2 = a + b
end
[Point.new(1, 2).as_json.keys, Pair.new(3, 4).total, Pair.new(3, 4).sum2, Struct.new(:q).new(5).as_json.values]
