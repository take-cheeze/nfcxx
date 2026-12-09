class Table < Hash
  def initialize(*pairs)
    super({})
    pairs.each_slice(2) { |k, v| self[k] = v }
  end

  def lookup(k)
    fetch(k) { key(k) }
  end

  def valid?(k)
    has_key?(k)
  end
end

t = Table.new(:a, 1, :b, 2)
r = []
r << t.class.to_s << t.is_a?(Hash) << t.size << t.lookup(:a) << t.lookup(2) << t.lookup(:zz) << t[:a] << t[:missing] << t.valid?(:b)
u = t.dup
u.delete(:a)
r << u.class.to_s << u.size << t.size << t.keys << t.to_a
r << Table.superclass.to_s << t.merge(c: 3).class.to_s << t.instance_of?(Hash) << t.instance_of?(Table) << (Table === t)
r << (Hash === t) << (Table === {}) << t.kind_of?(Table) << (t == { a: 1, b: 2 }) << t.inspect << Table.new.empty?
r << Table.new(:k, :v).map { |k, v| [v, k] } << Table.new(:x, 1).select { |_, v| v > 0 }.class.to_s
r
