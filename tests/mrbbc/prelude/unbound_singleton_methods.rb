# instance_method and public_instance_method of a singleton class
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
class R; class << self; attr_accessor :called; end; end
class A < R
  class << self
    attr_accessor :isolated
    alias :isolated? :isolated
    def engine_name(name = nil) = 1
    def two(a, b, &c) = 2
    delegate = 1
    def kw(a:, b: 1, **c) = 3
  end
end
k = A.singleton_class
%i[engine_name isolated? isolated isolated= two kw called].each { |m| t(m) { k.public_instance_method(m).parameters } }
t(1) { k.public_instance_method(:nope) }
t(2) { k.public_instance_method("two").parameters }
class A
  t(3) { singleton_class.public_instance_method(:isolated?).parameters }
end
t(5) { k.instance_method(:two).bind(A).call(1, 2) }
t(6) { k.instance_method(:two).bind(R) }
class B < A; end
t(7) { k.instance_method(:two).bind(B).call(1, 2) }
