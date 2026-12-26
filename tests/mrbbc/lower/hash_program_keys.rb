# A Hash of many keys whose class has a program hash and eql?: a lookup goes by the program's hash, as CRuby's does, so it asks for the hash
# of the key it looks up and not of every key it holds.
class HpkKey
  attr_reader :a, :b
  @asked = 0
  @compared = 0
  class << self
    attr_accessor :asked, :compared
  end
  def initialize(a, b)
    @a = a
    @b = b
  end
  def hash
    HpkKey.asked += 1
    [HpkKey, @a, @b].hash
  end
  def ==(other) = other.is_a?(HpkKey) && @a == other.a && @b == other.b
  def eql?(other)
    HpkKey.compared += 1
    self == other
  end
end
class HpkSame
  def hash = 7
  def eql?(other) = equal?(other)
end
class HpkBusy
  attr_reader :n
  def initialize(n, table)
    @n = n
    @table = table
  end
  def hash
    @table.size
    @n.hash
  end
  def eql?(other) = @n == other.n
end

hpk_h = {}
200.times { |i| hpk_h[HpkKey.new(i % 100, "x" + (i % 100).to_s)] = i }
hpk_out = [hpk_h.size, hpk_h[HpkKey.new(42, "x42")], hpk_h[HpkKey.new(42, "x41")], hpk_h.key?(HpkKey.new(99, "x99"))]
HpkKey.asked = 0
HpkKey.compared = 0
50.times { |i| hpk_h[HpkKey.new(i, "x" + i.to_s)] }
hpk_out << (HpkKey.asked < 1000) << (HpkKey.compared < 200)
hpk_out << hpk_h.delete(HpkKey.new(3, "x3")) << hpk_h[HpkKey.new(3, "x3")] << hpk_h[HpkKey.new(4, "x4")] << hpk_h.size
hpk_pairs = {}
60.times { |i| hpk_pairs[[i, HpkKey.new(i, i)]] = i }
hpk_out << hpk_pairs[[59, HpkKey.new(59, 59)]] << hpk_pairs[[59, HpkKey.new(58, 59)]]
hpk_same = Array.new(40) { HpkSame.new }
hpk_s = {}
hpk_same.each_with_index { |k, i| hpk_s[k] = i }
hpk_out << hpk_s.size << hpk_s[hpk_same[39]] << hpk_s[HpkSame.new]
hpk_t = {}
50.times { |i| hpk_t[HpkBusy.new(i, hpk_t)] = i }
hpk_out << hpk_t.size << hpk_t[HpkBusy.new(33, hpk_t)] << hpk_t[HpkBusy.new(50, hpk_t)]
begin
  hpk_h[Class.new(HpkKey) { def hash = raise("no hash") }.new(1, 1)]
rescue RuntimeError => e
  hpk_out << e.message
end
hpk_out << hpk_h[HpkKey.new(5, "x5")] << hpk_h.keys.uniq.size
hpk_out
