class A
  def foo = 1
  @api = self.public_instance_methods(false)
  def self.api = @api
end
def mk(sup)
  k = Class.new(A)
  k.define_singleton_method :public_instance_methods do |all = true|
    super(all) | sup.public_instance_methods
  end
  k
end
A.api
