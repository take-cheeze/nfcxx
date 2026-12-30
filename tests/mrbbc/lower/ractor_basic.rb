# Ractor (a runtime with worker threads: RT_CFLAGS="-DMRBBC_THREADS=1 -pthread" MRBBC_LOWER_FLAGS="--no-rt-direct --no-ic";
# run.sh skips ractor_* without them): blocks run on threads of their own, read what the starter shares, and their values
# come back as the starter's objects. The .want is CRuby 4.0's run with r.value for Ractor.value_of(r), but for the message
# of the refused constant, which is this runtime's.
class Point
  attr_reader :x, :y
  def initialize(x, y); @x = x; @y = y; end
  def dist2; @x * @x + @y * @y; end
end
base = Ractor.make_shareable([1, 2, 3])
table = Ractor.make_shareable({ "a" => [1, 2], "b" => [3], :c => "text" })
pts = Ractor.make_shareable((1..50).map { |i| Point.new(i, i + 1) })
rs = [10, 20, 30].map { |k| Ractor.new { base.map { |x| x * k } } }
strs = Ractor.new { (1..2000).map { |i| "s#{i}" }.select { |s| s.end_with?("7") }.size }
look = Ractor.new { [table["a"].sum, table["b"], table[:c].upcase, table.key?("z"), pts.map(&:dist2).sum, pts[3].x] }
bad = Ractor.new { raise ArgumentError, "from the Ractor" }
defs = Ractor.new { Object.const_set(:MadeInRactor, 1) }
err = begin; Ractor.value_of(bad); rescue ArgumentError => e; e.message; end
held = begin; Ractor.value_of(defs); rescue RuntimeError => e; e.message; end
junk = (1..3000).map { |i| [i] }.size
GC.start
[rs.map { |r| Ractor.value_of(r) }, Ractor.value_of(strs), Ractor.value_of(look), err, held, junk, Ractor.value_of(rs[0]).equal?(Ractor.value_of(rs[0])),
 Ractor.shareable?(base), Ractor.shareable?([1, "x"]), Ractor.shareable?(3), base.frozen?, table["a"].frozen?, pts[0].frozen?,
 (begin; Ractor.value_of(5); rescue TypeError; :none; end)]
