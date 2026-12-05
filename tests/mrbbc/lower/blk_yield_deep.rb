# A yield in a block three and four blocks deep in a method (BLKPUSH at the block's own depth): the method's block, read
# from the method's frame (the home), with a block parameter, keywords and optional parameters around it.
def m
  r = []
  [1].each { |a| [2].each { |b| [3].each { |c| r << yield(a + b + c) } } }
  [4].each { |a| [5].each { |b| [6].each { |c| [7].each { |d| r << yield(a + b + c + d) } } } }
  r
end

def g(x, y = 2, *rest, k: 1, &blk)
  out = []
  [x].each { |a| [y].each { |b| [k].each { |c| out << yield(a, b, c, rest) } } }
  out << blk.call(0, 0, 0, [])
  out
end

def h
  [1].map { |a| [a].map { |b| [b].map { |c| block_given_here(c) { |v| yield v } } } }
end

def block_given_here(v) = yield(v + 1)

def none
  [1].each { [2].each { [3].each { yield } } }
rescue LocalJumpError => e
  e.class
end

[m { |s| s * 10 }, g(1, k: 3) { |a, b, c, r| [a, b, c, r] }, g(1, 5, 6, 7) { |*a| a.flatten.sum }, h { |v| v * 100 }, none]
