# A plain class's own method named attr (or attr_reader) answers its instances only: the accessors of the program's classes
# stay bound. A module's or a class method of the name still defines accessors at run time.
class Ref
  def initialize(h) = @h = h
  def attr(name) = [@h.key?(name), @h[name]]
  def attr_reader(name) = "reader:#{name}"
end
class Point
  attr_reader :x, :y
  attr_accessor :tag
  def initialize(x, y)
    @x = x
    @y = y
  end
  def sum = @x + @y
end
module Loud
  def attr_writer(*names)
    @made = (@made || []) + names
    super
  end
  def made = @made
end
class Box
  extend Loud
  attr_writer :w, :h
  attr_reader :w
end
class Use
  def go(p, r)
    p.tag = :t
    b = Box.new
    b.w = 3
    [p.x, p.y, p.sum, p.tag, r.attr(:a), r.attr(:z), r.attr_reader(:q), b.w, Box.made]
  end
end
Use.new.go(Point.new(1, 2), Ref.new({ a: 5 }))
