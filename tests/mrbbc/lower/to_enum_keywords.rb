class Rel
  def in_batches(of: 2, start: 0, &blk)
    return to_enum(:in_batches, of: of, start: start) { 6 } unless blk
    [start, start + of].each(&blk)
    :done
  end
  def each_rec(label = "x", n: 1)
    return enum_for(:each_rec, label, n: n) unless block_given?
    n.times { |i| yield "#{label}#{i}" }
  end
end
r = Rel.new
e = r.in_batches(of: 5, start: 1)
[e.to_a, e.size, r.each_rec("a", n: 3).to_a, r.to_enum(:in_batches, of: 3).first(1), r.each_rec.to_a]
