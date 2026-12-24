# NameError#name and receiver, KeyError#key and receiver, FrozenError#receiver and its message
class Boo < KeyError
  def initialize = super("boo", receiver: 3, key: 4)
end
class Acc
  attr_accessor :a
end
def of
  yield
rescue StandardError => e
  e
end
def msg = of { yield }.message
acc = Acc.new.freeze
k = of { { a: 1 }.fetch(:b) }
b = of { raise Boo.new }
f = of { acc.a = 1 }
n = NameError.new("m", :x, receiver: 1)
c = of { begin; raise "a"; rescue; {}.fetch(1); end }
[k.key, k.receiver.size, b.message, b.key, b.receiver, f.receiver.equal?(acc), n.name, n.receiver, n.message,
 of { Undefined }.name, of { missing_call }.name, NameError.new("x").name, c.key, c.cause.message,
 KeyError.new("m", receiver: 1, key: 2).key, FrozenError.new("m", receiver: "s").receiver,
 msg { KeyError.new("x").key }, msg { KeyError.new("x").receiver }, msg { NameError.new("x").receiver },
 msg { KeyError.new("x", foo: 1) },
 msg { [1].freeze << 2 }, msg { "a".freeze << "b" }, msg { :a.instance_variable_set(:@a, 1) }, msg { Set[1].freeze << 2 },
 of { "x".freeze.upcase! }.receiver]
