# Array#intersect? when the program defines an intersect? of its own: its own receiver answers its own, an Array the builtin
class Range2
  def initialize(a, b); @a = a; @b = b; end
  def intersect?(o); @a <= o.last && o.first <= @b; end
  def first; @a; end
  def last; @b; end
end
def kinds(list)
  list.map(&:first).intersect?([:opt, :rest])
end
r = []
r << Range2.new(1, 5).intersect?(Range2.new(5, 9)) << Range2.new(1, 2).intersect?(Range2.new(3, 4))
r << kinds([[:req, :a], [:opt, :b]]) << kinds([[:req]])
r << [1, 2].intersect?([2, 3]) << [1].intersect?([2])
begin
  [1].intersect?(3)
rescue TypeError => e
  r << e.class
end
r
