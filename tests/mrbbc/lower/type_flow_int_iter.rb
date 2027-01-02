# TYPE_FLOW, INT_ITER_DROP: a method_missing takes a `times` block of an object that has none, and keeps it: the value of the
# block is what it hands back, so the Array the block gives is followed no further
class Keep
  def method_missing(name, *args, &blk) = name == :times ? blk.call(0) : super
  def respond_to_missing?(name, priv = false) = name == :times || super
end
class H
  def initialize(n)
    @a = [1, 2]
    @got = n.times { |i| @a }
  end
  def go
    @got[0] = "s" if @got.is_a?(Array)
    @a[0].to_s + "!"
  end
end
[H.new(Keep.new).go, H.new(2).go]
