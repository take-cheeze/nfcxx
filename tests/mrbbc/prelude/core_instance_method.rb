# instance_method of a core method, bound to an object whose class has its own
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
M = Module.instance_method(:name)
class Weird; def self.name = "other"; def self.to_s = "zz"; end
t(1) { [M.bind_call(Weird), M.bind_call(Comparable), M.bind(String).call] }
t(2) { Module.instance_method(:to_s).bind_call(Weird) }
t(3) { M.arity }
t(5) { Hash.instance_method(:key?).parameters }
t(6) { Object.instance_method(:hash).arity }
