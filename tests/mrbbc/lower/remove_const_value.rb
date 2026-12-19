module Holder
  X = 5
end
v = Holder.send(:remove_const, :X)
[v, Holder.const_defined?(:X)]
