# ThreadRactor (a runtime with worker threads: RT_CFLAGS="-DMRBBC_THREADS=1 -pthread" MRBBC_LOWER_FLAGS="--thread-state";
# run.sh skips thread_ractor_* without them): blocks run on threads of their own, read what the starter shares, and their values
# come back as the starter's objects. The .want is CRuby 4.0's run with Ractor and r.value in its place, but for the
# message of the refused constant, which is this runtime's.
class Point
  attr_reader :x, :y
  def initialize(x, y); @x = x; @y = y; end
  def dist2; @x * @x + @y * @y; end
end
base = ThreadRactor.make_shareable([1, 2, 3])
table = ThreadRactor.make_shareable({ "a" => [1, 2], "b" => [3], :c => "text" })
pts = ThreadRactor.make_shareable((1..50).map { |i| Point.new(i, i + 1) })
rs = [10, 20, 30].map { |k| ThreadRactor.new { base.map { |x| x * k } } }
strs = ThreadRactor.new { (1..2000).map { |i| "s#{i}" }.select { |s| s.end_with?("7") }.size }
look = ThreadRactor.new { [table["a"].sum, table["b"], table[:c].upcase, table.key?("z"), pts.map(&:dist2).sum, pts[3].x] }
bad = ThreadRactor.new { raise ArgumentError, "from the worker" }
defs = ThreadRactor.new { Object.const_set(:MadeInRactor, 1) }
err = begin; ThreadRactor.value_of(bad); rescue ArgumentError => e; e.message; end
held = begin; ThreadRactor.value_of(defs); rescue RuntimeError => e; e.message; end
junk = (1..3000).map { |i| [i] }.size
GC.start
[rs.map { |r| r.value }, ThreadRactor.value_of(strs), ThreadRactor.value_of(look), err, held, junk, ThreadRactor.value_of(rs[0]).equal?(ThreadRactor.value_of(rs[0])),
 ThreadRactor.shareable?(base), ThreadRactor.shareable?([1, "x"]), ThreadRactor.shareable?(3), base.frozen?, table["a"].frozen?, pts[0].frozen?,
 (begin; ThreadRactor.value_of(5); rescue TypeError; :none; end), (begin; 5.value; rescue NoMethodError; :no_value; end),
 strs.value]
