# ATTR_SELF_SITE: a call on self of no argument that may be a reader's has ATTR_SITE's cell, of the receiver's class, before
# its lookup (whose own cache is of one receiver object). A Struct's own methods read its members so, on many objects.
# What the program does to it: objects of two classes at one site (a subclass, another Struct through a shared module), a
# reader a subclass overrides, a singleton method and an extended module on one object, a private reader, a name that is
# a method in one class and a reader in another, an unset variable, a Float, a frozen receiver and a reader of a variable
# set outside the object's slots.
Plane = Struct.new(:top, :bottom, :minx, :maxx) do
  def mark(x, y1, y2)
    return if y1 > y2
    top[x] = [top[x], y1].min
    bottom[x] = [bottom[x], y2].max
    self.minx = [minx, x].min
    self.maxx = [maxx, x].max
  end
  def valid? = minx <= maxx
  def span = valid? ? maxx - minx : nil
end

module Sized
  def area = width * height
  def label = "#{name}:#{area}"
end

Box = Struct.new(:name, :width, :height) do
  include Sized
end

class Tile
  include Sized
  attr_reader :name, :width
  def initialize(name, w, h)
    @name = name
    @width = w
    @h = h
  end
  def height = @h + 0
end

class Wide < Tile
  def width = super * 2
end

class Secret
  def initialize(v) = (@code = v)
  def reveal = code + 1
  def twice = code * 2
  private
  attr_reader :code
end

class Loose
  attr_reader :a, :late
  def initialize(a) = (@a = a)
  def sum = (late || 0) + a
  def late!(v) = (@late = v; self)
end

planes = Array.new(40) { Plane.new(Array.new(8, 99), Array.new(8, -1), 8, -1) }
300.times { |i| planes[i % 40].mark((i / 40 + i % 3) % 8, i % 5, (i * 7) % 11) }
p planes.map(&:span), planes[3].top, planes[7].bottom, planes.count(&:valid?)

shapes = [Box.new("b", 2, 3), Tile.new("t", 4, 5), Wide.new("w", 4, 5), Box.new("f", 1.5, 2), Box.new("n", 2, 2.5)]
out = []
200.times { |i| out << shapes[i % 5].label if i % 37 == 0 }
p out, shapes.map(&:area)

s = Secret.new(20)
p (0...50).map { |i| i.odd? ? s.reveal : s.twice }.sum
begin
  s.code
rescue NoMethodError => e
  p e.class
end

one = Box.new("o", 3, 3)
def one.width = 10
module Tall
  def height = 100
end
two = Box.new("x", 3, 3)
two.extend(Tall)
boxes = [Box.new("p", 3, 3), one, two]
p (0...90).map { |i| boxes[i % 3].area }.sum, boxes.map(&:label)

ls = Array.new(6) { |i| Loose.new(i) }
p ls.map(&:sum)
ls[2].late!(10)
ls[4].late!(0.5)
p ls.map(&:sum), (0...60).map { |i| ls[i % 6].sum }.sum

# a name that is a reader in one class and a method that returns two values in another, destructured at a call on self
class Held
  attr_reader :pos
  def initialize(x) = (@pos = [x, x + 1])
  def pair
    a, b = pos
    a * 10 + b
  end
end

class Made < Held
  def initialize(x) = (@x = x)
  def pos = [@x, @x + 2]
end

hs = [Held.new(1), Made.new(3), Held.new(5)]
p (0...90).map { |i| hs[i % 3].pair }.sum, hs.map(&:pair)

fz = Plane.new([5], [1], 0, 0).freeze
p [fz.valid?, fz.span]
begin
  fz.mark(0, 1, 2)
rescue FrozenError => e
  p e.class
end
fz.top
