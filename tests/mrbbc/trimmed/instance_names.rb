# instance_methods as a Symbol block's name: its answer is the whole method lists' (mrbbc_core_methods is linked)
class Counter
  def bump = 1
end
names = [Counter].flat_map(&:instance_methods)
p names.include?(:bump), names.include?(:bump!), names.size > 20
