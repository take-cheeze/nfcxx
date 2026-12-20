module CA
  class << self
    def redef(owner, name, private: false, &block)
      owner.define_method(name, &block)
      owner.send(:private, name) if private
    end
  end
end
class A; end
class Agent
  def send(x)
    [:agent, x]
  end
end
CA.redef(A.singleton_class, :foo, private: true) { 1 }
CA.redef(A.singleton_class, "bar=", private: true) { |v| v }
CA.redef(A, :baz, private: false) { 2 }
[Agent.new.send(3), A.respond_to?(:foo), A.respond_to?(:foo, true), A.new.respond_to?(:baz), A.new.baz, A.respond_to?("bar=", true)]
