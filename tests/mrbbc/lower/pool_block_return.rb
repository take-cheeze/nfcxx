# A method whose block returns from it: its own last value is not its only return (class pools)
class Finder
  def initialize(v)
    @v = v
  end

  def pick(xs)
    xs.each { |x| return x if x == @v }
    1
  end

  def deep(xs)
    xs.each { |row| row.each { |x| return x if x == @v } }
    [0]
  end

  def plain(xs)
    xs.each { |x| @v = x }
    1
  end
end
found = Finder.new(nil).pick([1, nil])
deep = Finder.new(nil).deep([[1], [nil]])
p found.nil?, deep.nil?, Finder.new("b").pick(["a", "b"]) + "!", Finder.new(3).pick([]) + 1, Finder.new(3).plain([4]).nil?
