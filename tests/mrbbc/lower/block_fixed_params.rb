# A parameter no instruction sets again reads the same in a block whenever the block runs, kept or not.
class Rec
  attr_reader :v
  def initialize(v) = @v = v
  def twice = @v * 2
end
class Other
  def twice = :other
end
class Each
  def initialize(xs) = @xs = xs
  def each
    i = 0
    while i < @xs.size
      yield @xs[i]
      i += 1
    end
  end
end
class Use
  def kept(rec, n) = Proc.new { rec.twice + n }
  def later(rec, n)
    @later = lambda { |k| rec.twice + n + k }
    self
  end
  def run = @later.call(1)
  def walk(list, rec)
    out = []
    list.each { |x| out << rec.twice + x }
    out
  end
  # set again: the block reads what the register holds when it runs
  def reset(rec, n)
    blk = Proc.new { rec.twice }
    rec = Other.new if n > 0
    blk.call
  end
  def by_block(rec, list)
    list.each { |x| rec = Other.new if x > 2 }
    Proc.new { rec.twice }.call
  end
  def opt(rec, n = 1)
    Proc.new { rec.twice + n }.call
  end
end
u = Use.new
r = Rec.new(5)
out = [u.kept(r, 1).call, u.later(r, 2).run, u.walk(Each.new([1, 2]), r), u.walk([3], r), u.reset(r, 0), u.reset(r, 1)]
out << u.by_block(r, [1]) << u.by_block(r, [3]) << u.opt(r) << u.opt(r, 4)
out
