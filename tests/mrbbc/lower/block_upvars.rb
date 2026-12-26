# BLOCK_UPVARS and the parameters of a block a builtin runs: a block given to each, map and the like has the kinds of the
# locals it reads and of the element it is given. Each case has a way the kind could be wrong.
class A
  def tag = :a
  def n = 1
end
class B
  def tag = :b
  def n = 2.5
end
class Each
  def initialize(*xs) = @xs = xs
  def each
    @xs.each { |x| yield x }
    yield B.new
  end
  def keep(&blk) = @blk = blk
  def run = @blk.call
end
class Loops
  def params
    xs = [A.new, A.new]
    out = []
    xs.each { |x| out << x.tag }
    xs.each_with_index { |x, i| out << x.n + i }
    out << xs.map { |x| x.tag } << xs.select { |x| x.n == 1 }.size << xs.any? { |x| x.tag == :b }
    h = { 1 => A.new }
    h.each { |k, v| out << v.tag << k + 1 }
    h.each_value { |v| out << v.n }
    out
  end
  def mixed_elems
    xs = [A.new]
    xs << B.new
    xs.map { |x| x.tag }
  end
  def with_nil
    xs = [A.new, nil]
    xs.map { |x| x.nil? ? :none : x.tag }
  end
  def pairs
    xs = [[A.new, 1], [B.new, 2]]
    xs.map { |x, y| [x.tag, y] }
  end
  def own_each
    e = Each.new(A.new)
    out = []
    e.each { |x| out << x.tag }
    out
  end
  def reads
    a = A.new
    n = 3
    [1, 2].map { |i| a.tag.to_s + (i + n).to_s }
  end
  def sets
    a = A.new
    [1, 2].each { |i| a = B.new if i == 2 }
    [1].map { a.tag }
  end
  def nested_set
    a = A.new
    [1].each { [2].each { a = B.new } }
    [1].map { a.tag }
  end
  def kept
    a = A.new
    e = Each.new
    e.keep { a.tag }
    a = B.new
    e.run
  end
  def later
    a = A.new
    f = -> { a.tag }
    a = B.new
    f.call
  end
  def fills
    xs = [A.new]
    h = {}
    xs.each { |x| h[x.n] = x }
    ys = []
    h.each { |k, v| ys << v }
    h[2] = B.new
    [1].each { ys << B.new }
    [h[1].tag, h[2].tag, ys[0].tag, ys[-1].tag]
  end
  def rebound
    xs = [A.new]
    out = []
    xs.each do |x|
      out << x.tag
      x = B.new
      out << x.tag
    end
    out
  end
end
# (blocks given to methods of the program: one that only yields, one that passes its block on, one that keeps it)
class Walker
  def initialize = @kept = nil
  def each_one
    yield 1
    yield 2
  end
  def pass_on(&blk) = each_one(&blk)
  def twice(&blk)
    pass_on(&blk)
    blk.call(3) if blk
  end
  def hold(&blk) = @kept = blk
  def again = @kept.call(0)
end
class Loops
  def program_blocks
    w = Walker.new
    a = A.new
    h = { 0 => a }
    out = []
    w.each_one { |i| out << a.tag << h[0].tag }
    w.twice { |i| out << a.tag if i == 3 }
    w.hold { |i| a.tag }
    a = B.new
    out << w.again
    g = { 0 => A.new }
    w.hold { |i| g[0] = B.new }
    w.again
    out << g[0].tag
  end
end
l = Loops.new
out = [l.params, l.mixed_elems, l.with_nil, l.pairs, l.own_each, l.reads, l.sets, l.nested_set, l.kept, l.later, l.fills, l.rebound,
       l.program_blocks]
out
