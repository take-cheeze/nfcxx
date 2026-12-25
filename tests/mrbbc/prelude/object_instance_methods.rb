# Object.instance_methods: Object's own, those of a module it prepends or includes, and Kernel's
class Object
  def as_x(o = nil) = 1
end
class Array
  def as_x(o = nil) = 2
  def only_a = 1
end
module Kernel
  def kx = 1
end
class Array
  def kx = 2
end
p Object.instance_methods.include?(:as_x), Object.instance_methods.include?(:kx), Object.instance_methods.include?(:dup)
d = Array.instance_methods - Object.instance_methods
p d.include?(:as_x), d.include?(:only_a), d.include?(:kx), d.include?(:to_s), d.include?(:map)
module Pre
  def pre_m = 1
end
class Object
  prepend Pre
  def after_pre = 1
end
module Pre2
  def pre_m = 3
end
class Own
  prepend Pre2
  def own_m = 1
  def pre_m = 2
end
p Object.instance_methods.include?(:pre_m), Object.instance_methods.include?(:as_x), Object.instance_methods.include?(:after_pre)
p Own.instance_methods(false).sort, Array.instance_methods.include?(:pre_m), Own.new.methods.include?(:kx)
p "".private_methods.include?(:as_x)
