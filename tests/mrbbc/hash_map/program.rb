# Hash#map with a block: the block gets each [key, value] pair (destructured by |key, value|, or whole with one parameter),
# and the result is an Array of the block's values, in the hash's order.
module HashMapProbe
  def self.pairs(h)
    h.map { |k, v| [k, v.to_s].freeze }
  end

  def self.joined(h)
    h.map { |pair| pair[0].to_s + "=" + pair[1].to_s }.join(";")
  end

  # Bignum keys, alone and inside Array keys, in a Hash large enough to be indexed
  def self.big_keys
    h = {}
    100.times { |i| h[[:k, (1 << 80) + i]] = i; h[(1 << 90) + i] = -i }
    a = [h.size, h[[:k, (1 << 80) + 7]], h[(1 << 90) + 99], h[[:k, 1]], h.key?((1 << 90) + 100)]
    a + [h.delete((1 << 90) + 3), h.size, h[(1 << 90) + 4]]
  end

  def self.empty_count(h)
    h.map { |k, v| k }.size
  end
end
