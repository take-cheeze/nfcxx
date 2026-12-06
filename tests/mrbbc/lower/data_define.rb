# Data.define of literal members (CRuby's Data; the pinned mruby has none): keyword and positional new, the readers, ==,
# eql?, hash, to_h, members, with, inspect and to_s, frozen instances, and the ArgumentErrors of a missing, an unknown or
# an extra argument. The literal block runs as a class block: its defs are methods of the class (private ones too), `def
# self.m` a class method, super in a method reaches Data's builtin (to_h, inspect), and a member is read by a self call.
Point = Data.define(:x, :y) do
  def sum = x + y
  def to_h = super.merge(sum: sum)
  def self.origin = new(x: 0, y: 0)
  def moved(dx) = with(x: x + dx)
  def bump = (@x = 1)
  private
  def secret = :s
end
module Shapes
  Size = Data.define(:w, :h)
  Empty = Data.define
end
Anon = [Data.define(:z)]
class Pair < Data.define(:left, :right)
  def total = left + right
  def inspect = super.then { |s| "<pair #{s}>" }
end
class Row < Struct.new(:id, :text)
  def label = "#{id}:#{text}"
end
def err
  yield
rescue => e
  [e.class, e.message]
end
a = Point.new(1, 2)
b = Point.new(x: 1, y: 2)
c = Point.new(y: 2.0, x: 1)
r = [a, a.x, a.y, a.sum, a == b, a.eql?(b), a == c, a.eql?(c), a.hash == b.hash, a.frozen?, a.to_h, Point.members]
r << a.members << Point.origin << a.moved(5) << a.with.equal?(a) << a.with(y: 7) << a.inspect << a.to_s << "#{a}"
r << Shapes::Size.new(w: 1, h: 2) << Shapes::Empty.new << Anon[0].new(z: 3) << Shapes::Size.name << Point.new("x" => 1, "y" => 2)
r << err { Point.new(1) } << err { Point.new } << err { Point.new(1, 2, 3) } << err { Point.new(x: 1, y: 2, z: 3) }
r << err { Point.new(x: 1, y: 2, z: 3, w: 4) } << err { Point.new(x: 1, z: 3) } << err { a.with(1) } << err { a.with(z: 1) }
r << err { Point.new(1, y: 2) } << err { Shapes::Empty.new(1) } << err { a.bump }.first << err { a.secret }.first
r << { a => 1 }[b] << { a => 1, c => 2 }.size << (Point.superclass == Data) << Point.new(x: [1], y: { k: 2 })
r << Pair.new(left: 1, right: 2).total << Pair.new(3, 4) << (Pair.new(1, 2) == Pair.new(1, 2)) << Pair.new(1, 2).to_h
r << Row.new(1, "a").label << Row.new(2, "b") << Pair.members
r
