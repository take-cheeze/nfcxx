# BLK_REC_WIDE: a literal block is a record also at a site inside a block body (the record is the block's, with its disp) and
# at a site in a body with rescue or ensure (the record is the region function's, and the block register is made nil after
# the protect call). One site of each kind calls, in turn, callees that only yield, keep the block, pass it on, are
# method_missing, or are redefined; the blocks break, return and raise through the record, make closures that are called
# after their frames are gone, and the block bodies that hold the sites run many times and re-enter themselves.
class WrYield
  def go(x)
    yield(x) + yield(x + 1)
  end
  def twice
    yield
    yield
  end
end
class WrKeep
  attr_reader :held
  def initialize = @held = []
  def go(x, &b)
    @held << b
    b.call(x)
  end
end
class WrPass
  def go(x, &b) = [x, x + 1].map(&b).sum
end
class WrMissing
  attr_reader :held
  def initialize = @held = []
  def method_missing(name, *args, &b)
    @held << b
    b.call(args[0]) + 1000
  end
  def respond_to_missing?(*) = true
end
class WrLater
  def go(x) = yield(x)
end
class WrRaise
  def go(x)
    raise IOError, "io#{x}" if x == 2
    yield(x)
  end
end
# sites inside a block body (depth 2), and inside that block's block (depth 3)
def wr_nested(o, n)
  a = n * 10
  r = []
  [1, 2].each do |i|
    b = i + a
    r << o.go(n) { |v| v + a + b + i }
    [5].each do |j|
      c = j + b
      r << o.go(i) { |v| v + a + c + j + i }
    end
  end
  r
end
def wr_nested_break(o, n)
  [3, 4].map do |i|
    a = i
    r = o.go(n) { |v| break v + a + 500 if v > 2; v }
    r + 1
  end
end
def wr_nested_return(o, n)
  [1, 2].each do |i|
    o.go(n) { |v| return -v - i if v.odd?; v }
  end
  :none
end
def wr_nested_raise(o, n)
  [1].map do |i|
    begin
      o.go(n) { |v| raise ArgumentError, "e#{v + i}" if v % 4 == 0; v }
    rescue ArgumentError => e
      e.message
    end
  end
end
def wr_nested_keep(o, n, keep)
  [n, n + 1].each do |i|
    a = i + 3
    o.go(i) { |v| keep << -> { a + v + i }; v }
  end
end
# a block body with a site that re-enters itself
def wr_recur(o, n, depth, acc)
  [depth].each do |d|
    acc << o.go(d) { |v| v + n + d }
    wr_recur(o, n, d - 1, acc) if d > 0
    acc << o.go(d) { |v| v * 2 + d }
  end
  acc
end
def wr_clobber(d, x)
  a = [x, d, x + d]
  d == 0 ? a.sum : wr_clobber(d - 1, x) + a[0]
end
# sites in a body with rescue and ensure
def wr_rescue(o, n, log)
  a = n + 1
  r = begin
    o.go(n) { |v| v + a }
  rescue IOError => e
    log << e.message
    o.go(n + 5) { |v| v - a }
  ensure
    log << o.go(1) { |v| v + a + 100 }
  end
  # (the regions' C frames are gone: calls write over them, and a collection reads this frame's registers)
  wr_clobber(40, n)
  GC.start if n.odd?
  r + o.go(n + 10) { |v| v * a }
end
def wr_rescue_raise(o, n)
  begin
    o.go(n) { |v| raise KeyError, "k#{v}" if v > 1; v }
  rescue KeyError => e
    x = e.message
    y = begin
      o.go(n) { |v| raise TypeError, "t#{v}" }
    rescue TypeError => f
      f.message
    end
    wr_clobber(30, n)
    GC.start if n == 2
    "#{x}/#{y}"
  end
end
def wr_rescue_break(o, n)
  begin
    r = o.go(n) { |v| break v + 700 if v == n; v }
    r + 1
  ensure
    o.twice { n } if o.respond_to?(:twice) && !o.is_a?(WrMissing)
  end
end
def wr_rescue_keep(o, n, keep)
  begin
    a = n * 2
    o.go(n) { |v| keep << -> { a + v }; v }
  rescue StandardError
    -1
  end
end
def wr_loop_retry(o, n)
  tries = 0
  begin
    tries += 1
    o.go(n) { |v| raise IOError, "again" if tries < 3; v + tries }
  rescue IOError
    retry if tries < 3
    -tries
  end
end
objs = [WrYield.new, WrKeep.new, WrPass.new, WrMissing.new, WrLater.new, WrRaise.new]
out = []
keep = []
log = []
3.times do |round|
  5.times do |n|
    objs.each do |o|
      out << wr_nested(o, n) rescue out << :io1
      out << wr_nested_break(o, n) rescue out << :io2
      out << wr_nested_return(o, n) rescue out << :io3
      out << wr_nested_raise(o, n) rescue out << :io4
      wr_nested_keep(o, n, keep) rescue out << :io5
      out << wr_recur(o, n, 3, []) rescue out << :io6
      out << wr_rescue(o, n, log) rescue out << :io7
      out << wr_rescue_raise(o, n) rescue out << :io8
      out << wr_rescue_break(o, n) rescue out << :io9
      out << wr_rescue_keep(o, n, keep) rescue out << :io10
      out << wr_loop_retry(o, n) rescue out << :io11
    end
  end
  GC.start
  if round == 0
    class WrLater
      def go(x, &b)
        (@held ||= []) << b
        b.call(x) + 7
      end
      attr_reader :held
    end
  elsif round == 1
    class WrYield
      def go(x) = yield(x) * 3
    end
  end
end
held = objs[1].held + objs[3].held + objs[4].held
flat = out.map(&:inspect).join(",")
[out.size, flat.size, flat.sum, out.first(24), out.last(12), log.size, log.sum { |v| v.is_a?(String) ? v.size : v }, held.size,
 held.first(40).each_with_index.map { |b, i| (b.call(i) rescue "x").to_s }.join(","), keep.size, keep.map(&:call).sum,
 keep.first(30).map(&:call)].inspect
