# a self call of private_instance_methods (and the other Module reflection names) in a class_eval block of a module known at
# run time (delegate.rb: `kernel.class_eval { private_instance_methods.each { ... } }`)
class MethodSet
  def class_eval(&block) = (@blocks ||= []) << block
end
class Target
  def pub = 1
  def instance_names = 3
  private def priv = 2
end
def names(k)
  k.class_eval do
    [private_instance_methods(false).include?(:priv), public_instance_methods(false).include?(:pub), instance_methods(false).include?(:instance_names), instance_methods(false).include?(:priv)]
  end
end
names(Target)
