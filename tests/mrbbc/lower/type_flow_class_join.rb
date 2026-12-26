# CLASS_JOIN: a parameter given one of several classes of a family makes an instance of the family with new, and the
# initialize of no other class takes its arguments.
class Rec
  attr_reader :row, :path
  def initialize(row, path)
    @row = row
    @path = path
  end
  def check = @row.size + @path.size
  def self.label = :rec
end
class Title < Rec
  def check = super + 1
  def self.label = :title
end
class Screen < Rec
  def initialize(row, path)
    super(row, path + "!")
  end
end
class Other
  attr_reader :a, :b
  def initialize(a, b)
    @a = a
    @b = b
  end
  def sum = @a + @b * 2
  def self.label = :other
end
class Reader
  def table(klass, name) = klass.new([1, 2], "p." + name)
  def title = table(Title, "t")
  def screen = table(Screen, "s")
  def plain = table(Rec, "r")
  def pick(n) = n > 0 ? Title : Screen
  def made(n) = pick(n).new([n], "x").check
  def label(n) = (n > 0 ? Title : Other).label
  def any(n) = (n > 0 ? Rec : Other).new(n, 3)
end
r = Reader.new
o = Other.new(1, 2)
out = [r.title.check, r.screen.check, r.plain.check, r.screen.path, r.made(1), r.made(0), o.sum, r.label(1), r.label(0)]
out << r.any(0).sum << r.any(1).row
out
