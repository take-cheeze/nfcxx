m = Module.new
m.module_eval do
  def pub_m; end
  private def priv_m; end
  protected def prot_m; end
end
n = Module.new
n.module_eval do
  module_function
  def foo(x) = x * 2
  public
  def baz(x) = x * 4
end
c = Class.new
c.class_eval do
  def hi = "hi"
end
[m.public_method_defined?(:pub_m), m.private_method_defined?(:priv_m), m.protected_method_defined?(:prot_m),
 n.foo(3), n.respond_to?(:baz), c.new.hi]
