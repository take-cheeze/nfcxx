# Kernel#respond_to? as an UnboundMethod, bound and called with a name built at run time.
class RtuK
  def rtu_one; 1; end
  def rtu_two; 2; end
  def rtu_end; 0; end
end
pre = %w[rtu_].first
o = RtuK.new
um = Kernel.instance_method(:respond_to?)
[um.bind(o).call(pre + "one"), um.bind(o).call((pre + "two").to_sym), um.bind(o).call(pre + "nope"), um.bind_call(o, pre + "two")]
