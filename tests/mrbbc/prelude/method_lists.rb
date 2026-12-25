# public_methods, private_methods, protected_methods and methods
module M; def mm = 1; private def mp = 1; end
class A; def a = 1; protected def ap = 1; private def apr = 1; end
class B < A; include M; def b = 1; private def bp = 1; protected def bq = 1; def self.k = 1; class << self; private def kp = 1; end; end
b = B.new
def b.s = 1
class << b; private def sp = 1; end
own = %i[mm mp a ap apr b bp bq k kp s sp]
c = B.new
p b.public_methods(false) & own, b.public_methods & own, b.private_methods(false) & own, b.private_methods & own
p b.protected_methods(false) & own, b.protected_methods & own, c.public_methods(false) & own, c.public_methods(true) & own
p B.public_methods(false) & own, B.private_methods & own, B.public_methods & own
p c.public_methods.include?(:to_s), c.public_methods.include?(:puts), c.private_methods.include?(:puts)
p c.methods.grep(/__super__/), B.instance_methods.grep(/__super__/), [].methods.grep(/__super__/)
p (c.public_methods - A.public_instance_methods(true)) & (own + [:to_s, :hash])
p B.public_instance_methods(true).include?(:to_s)
