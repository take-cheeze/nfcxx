# ARRAY_ELEMS for a Hash literal: what its values are. A is what the code plainly stores; each case gets a B in by another
# way, and the read after it must call B's method.
class A
  def tag = :a
end
class B
  def tag = :b
end
$kept = nil
class Table
  attr_reader :rows
  def initialize
    @rows = { 1 => A.new }
    @own = {}
    @list = []
  end
  def put(k, v) = @own[k] = v
  def tag(k) = @own[k].tag
  def missing = @own[:none].nil?
  def row_tag = @rows[1].tag
  def fill(n)
    i = 0
    while i < n
      @own[i] = A.new
      i += 1
    end
    @own.size
  end
  # (an Array filled from a Hash's values)
  def collect
    @list.clear
    i = 0
    while i < 3
      v = @own[i]
      @list.push(v) if v
      i += 1
    end
    @list[0].tag
  end
  def give = @own
end
class HCases
  def plain
    h = { x: A.new }
    h[:y] = A.new
    h.store(:z, A.new)
    [h[:x].tag, h[:y].tag, h.fetch(:z).tag, h[:none].nil?, h.size, h.key?(:x), h.delete(:y).tag, h.keys]
  end
  def by_local
    h = { x: A.new }
    g = h
    g[:x] = B.new
    h[:x].tag
  end
  def by_param
    h = { x: A.new }
    poke(h)
    h[:x].tag
  end
  def poke(t) = t[:x] = B.new
  def by_reader
    t = Table.new
    t.rows[1] = B.new
    t.row_tag
  end
  def by_return
    t = Table.new
    t.put(:k, A.new)
    t.give[:k] = B.new
    t.tag(:k)
  end
  def by_block
    h = { x: A.new }
    [1].each { h[:x] = B.new }
    h[:x].tag
  end
  def by_global
    h = { x: A.new }
    $kept = h
    $kept[:x] = B.new
    h[:x].tag
  end
  def by_merge
    h = { x: A.new }
    g = { x: B.new }
    h.merge!(g)
    k = { x: A.new }
    k.update({ x: B.new })
    [h[:x].tag, k[:x].tag, g[:x].tag]
  end
  def by_default
    h = { x: A.new }
    h.default = B.new
    h[:none].tag
  end
  def by_nested
    inner = { x: A.new }
    outer = { o: inner }
    outer[:o][:x] = B.new
    inner[:x].tag
  end
  def by_array
    inner = { x: A.new }
    list = [inner]
    list[0][:x] = B.new
    inner[:x].tag
  end
  def by_each_value
    h = { x: A.new }
    g = h.each { |k, v| v }
    g[:x] = B.new
    h[:x].tag
  end
  def by_splat(**opts)
    h = { x: A.new }
    take(**h)
    j = { **h, y: B.new }
    [h[:x].tag, j[:y].tag, opts.size]
  end
  def take(**all) = all[:x] = B.new
  def by_join(flag)
    h = flag ? { x: A.new } : { x: B.new }
    h[:x].tag
  end
  def by_key
    k = [A.new]
    h = { k => A.new }
    h.keys[0][0] = B.new
    [k[0].tag, h[k].nil?]
  end
  def kept
    h = { 1 => A.new, 2 => A.new }
    g = h.select { |k, v| k > 1 }
    h.each { |k, v| v }
    h.freeze
    [h[2].tag, g.size, h.frozen?, h.values.size, h.any? { |k, v| v.tag == :a }, h.to_h.equal?(h)]
  end
end
c = HCases.new
t = Table.new
out = [c.plain, c.by_local, c.by_param, c.by_reader, c.by_return, c.by_block, c.by_global, c.by_merge, c.by_default, c.by_nested,
       c.by_array, c.by_each_value, c.by_splat, c.by_join(true), c.by_join(false), c.by_key, c.kept]
out << t.fill(3) << t.tag(1) << t.missing << t.collect
t.put(0, B.new)
out << t.tag(0) << t.collect
out
