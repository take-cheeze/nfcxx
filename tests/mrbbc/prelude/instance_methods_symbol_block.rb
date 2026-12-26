# instance_methods and its kin sent by a Symbol's block (classes.flat_map(&:public_instance_methods))
class A; def a; end; def b; end; private def c; end; protected def d; end; def self.e; end; end
class B < A; def f; end; end
module M; def g; end; end
class C2 < B; include M; private :a; end
p A.public_instance_methods(false).sort, B.public_instance_methods(false), (B.public_instance_methods - Object.public_instance_methods).sort
p (C2.public_instance_methods - Object.instance_methods).sort, M.public_instance_methods, A.private_instance_methods(false), A.protected_instance_methods(false)
p C2.public_instance_methods(false), C2.private_instance_methods(false)
p Array.public_instance_methods(false).include?(:map), Array.public_instance_methods.include?(:map), Array.public_instance_methods.include?(:tap)
p [A, B].map { |k| k.public_instance_methods(false).size }
p [A, B].flat_map(&:public_instance_methods).tally[:b], [A].map(&:private_instance_methods).first.include?(:c), [M].flat_map(&:instance_methods)
