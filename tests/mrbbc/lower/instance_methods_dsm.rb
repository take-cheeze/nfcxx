class Wrapper
  def self.delegating(klass)
    klass.define_singleton_method :public_instance_methods do |all = true|
      super(all) | [:extra]
    end
    klass.define_singleton_method :instance_methods do |all = true|
      super(all) | [:extra2]
    end
  end
end
class Plain
  def a1 = 1
  def b1 = 2
  API = self.public_instance_methods(false)
  API2 = public_instance_methods(false)
  API3 = instance_methods(false)
end
class Dg
  def c1 = 3
  Wrapper.delegating(self)
  API = self.public_instance_methods(false)
  API2 = instance_methods(false)
end
def has(l) = [l.include?(:a1), l.include?(:b1), l.include?(:c1), l.include?(:extra), l.include?(:extra2)]
[[Plain::API, Plain::API2, Plain::API3, Dg::API, Dg::API2, Dg.public_instance_methods(false)].map { |l| has(l) },
 Plain::API.size, Dg::API.size, Dg::API2.size]
