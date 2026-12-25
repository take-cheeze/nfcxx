# frozen_string_literal: false

# Kernel#method and instance_method of builtin methods by their name (ActiveRecord's check for dangerous names)
class Ba; def self.zip2 = 1; end
def own(a, b, n) = a.method(n).owner == b.method(n).owner
p own(Ba, Object, :open), own(Ba, Object, :system), own(Ba, Object, :puts), own(Ba, Object, :respond_to?)
p Ba.method(:open).owner, Ba.method(:name).owner, Ba.method(:new).owner
pr = proc { |a, b| [a, b] }
p pr.method(:call).arity, pr.method(:call).call(1, 2), [3, 4].method(:first).call, [1, 2].method(:push).arity
p "ab".method(:upcase).call, 3.method(:+).call(4)
begin; [1].method(:nope); rescue NameError => e; p e.name; end
class Pm < BasicObject
  [:class, :respond_to?, :is_a?].each { |m| define_method(m, ::Object.instance_method(m)) }
end
p Pm.new.is_a?(Pm), Pm.new.class, Pm.new.respond_to?(:zork)
class Hs; def clear = 1; def reset = 2; end
bl = lambda { |k| k.class_eval { undef :clear if method_defined?(:clear); def clear = 7 } }
bl.call(Hs)
p Hs.new.clear, Hs.new.reset
lambda { |k| k.class_eval { undef :reset } }.call(Hs)
p Hs.method_defined?(:reset)
class At; class << self; def ao = singleton_class.attached_object; end; end
p At.ao, At.singleton_class.attached_object
begin; At.attached_object; rescue TypeError => e; p e.message; end
def ra(x) = Rational(x)
p 0.0r, 0.6r.to_f, ra("4.1"), ra(4), ra(0.5), Rational("3/6"), "0.6".to_r
h = {0.6r => 1}; p h[0.6r], h.key?(0.5r), (1 in Rational), (0.6r in Rational)
