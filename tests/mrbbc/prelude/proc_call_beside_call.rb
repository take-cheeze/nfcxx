# frozen_string_literal: true

# Procs and Methods called with a splat, keywords or a block in a program whose classes have a `call` of their own, and `call` of an object
# with only a method_missing
class V; def method_missing(n, *a, **k) = [n, a, k]; end
class T
  def call(*a, **k) = [:t, a, k]
end
class U
  def call(*a) = [:u, a]
end
l = lambda { |*a, **k| [a, k] }
m = [1, 2].method(:push)
b = [4, 5]
p l.call(1, q: 1)
p l.call(*b)
p l.call(*b, q: 1)
p l.call(1, 2)
p l.call(1) { 3 }
p l.(1, q: 1), l[1, q: 1]
p T.new.call(1, q: 2), T.new.call(*b), U.new.call(*b), U.new.call(3, x: 1)
begin; 3.call(*b); rescue NoMethodError; p :no; end
begin; 3.call(1, z: 2); rescue NoMethodError; p :no; end
p V.new.call(1, q: 2), V.new.call(*b), V.new.call(*b) { 1 }, V.new.call(1)
