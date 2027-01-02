# TYPE_FLOW, ARRAY_NEW: what Array.new gives is an Array of the items given, and the programs where the items are not those
Pt = Struct.new(:x)
class H
  def initialize(n, src)
    @zero = Array.new(n, 0)
    @nil = Array.new(n)
    @empty = Array.new
    @flt = Array.new(n, 0.5)
    @copy = Array.new(src)
    @blk = Array.new(n) { |i| i.to_s }
    @shared = Array.new(n, [1])
    @pts = Array.new(n, Pt.new(1))
    @mixed = Array.new(n, 1)
  end
  def poke
    @mixed[1] = "s"
    @shared[0] << "t"
    @copy[0] << "u"
    @pts[0].x = 2.5
  end
  def go
    out = []
    out << @zero[0] + 1 << @zero[5].inspect << @nil[0].inspect << @empty.size << @flt[1] * 2
    @empty << "e"
    out << @empty[0] + "!" << @copy[0] << @blk[1] + "?"
    poke
    out << @mixed[1] + "!" << @mixed[0] + 1 << @shared[1] << @copy[0] << @pts[1].x + 1
  end
end
src = [[1]]
[H.new(3, src).go, src]
