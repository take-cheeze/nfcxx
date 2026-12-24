# ISA_INLINE (class_test) for the class of a Struct.new: no String, Array, Hash or Integer is of it, however it is named.
Point = Struct.new(:x, :y)
Size = Struct.new(:w) do
  def twice = w * 2
end
class Box < Struct.new(:side)
  def area = side * side
end
class Crate < Box; end
class Dot < Point; end
module Geo
  Line = Struct.new(:from, :to)
end
# not a Struct's class: the block's break gives the value, a choice, a second name of String
Broken = Struct.new(:a) { break String }
Chosen = ARGV.size > 100 ? Struct.new(:a) : String
Turned = ARGV.size < 100 ? String : Struct.new(:a)
class Odd < (ARGV.size < 100 ? String : Struct.new(:a)); end
def pick(v)
  case v
  when Dot then :dot
  when Point then :point
  when Size then :size
  when Crate then :crate
  when Box then :box
  when Geo::Line then :line
  when Odd then :odd
  when Broken then :broken
  else :other
  end
end
def tests(v)
  [v.is_a?(Point), v.is_a?(Size), v.is_a?(Box), v.is_a?(Dot), v.is_a?(Geo::Line), v.is_a?(Broken), v.is_a?(Chosen), v.is_a?(Turned),
   v.is_a?(Odd), v.is_a?(Struct)]
end
def bits(a) = a.map { |x| x ? "1" : "0" }.join
vals = [Point.new(1, 2), Dot.new(3, 4), Size.new(5), Box.new(6), Crate.new(7), Geo::Line.new(1, 2), Odd.new("o"), "s", [1], {a: 1}, 3,
        1.5, nil, :sym]
[vals.map { |v| pick(v) }, vals.map { |v| bits(tests(v)) }, vals[2].twice, vals[3].area]
