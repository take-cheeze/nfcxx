class EqBox
  def initialize(v)
    @v = v
  end
  def ==(other)
    other.is_a?(EqBox) && @v == other.val
  end
  def val
    @v
  end
end
a = [1, 2, 3]
p1 = a.pop
b = [10, 20, 30, 40]
c = [1, 2]
c.concat([3], [4, 5])
d = [1, 2]
d.concat(d)
h = {a: 1, "b" => nil}
[[p1, a, [].pop], b.drop(2), b.drop(0), b.drop(9), b.drop(1.9), c, d, [1].concat, [h.key?(:a), h.has_key?("b"), h.member?(:c), h.include?(:a), h.include?(:c)], [[1, "a", nil].include?("a"), [1, 2].include?(3), [EqBox.new(7)].include?(EqBox.new(7)), [EqBox.new(7)].include?(EqBox.new(8))]]
