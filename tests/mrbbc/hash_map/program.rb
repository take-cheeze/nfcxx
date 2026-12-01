# Hash#map with a block: the block gets each [key, value] pair (destructured by |key, value|, or whole with one parameter),
# and the result is an Array of the block's values, in the hash's order.
module HashMapProbe
  def self.pairs(h)
    h.map { |k, v| [k, v.to_s].freeze }
  end

  def self.joined(h)
    h.map { |pair| pair[0].to_s + "=" + pair[1].to_s }.join(";")
  end

  def self.empty_count(h)
    h.map { |k, v| k }.size
  end
end
