# `**nil`, and the define_method super that passes nothing (a RuntimeError, where super() calls). Compiled with --mruby41; the .want
# is CRuby's.
def f(a, **nil) = a
def g(a, b = 2, *c, **nil, &d) = [a, b, c, d&.call]
def none(**nil) = 1
def key_yield = yield(1, k: 3)
def caught
  yield
rescue StandardError => e
  [e.class.name, e.message]
end
class Base
  def f(*a, **k) = [a, k.to_a, block_given?]
  def g = :g
end
class Sub < Base
  def f(x, **nil) = [super, [1].map { [2].map { [3].map { super } } }]
  define_method(:g) { [super(), :sub] }
end
class Sub2 < Base
  define_method(:g) { super }
end
class Sub3 < Base
  define_method(:g) { [1].map { super } }
end
class Sub4 < Base
  def g = [1].map { [2].map { super } }
end
class Named < Base
  def g = [1, super, yield]
  def h(b = block_given?) = b
end
pr = proc { |a, **nil| a }
result = [f(1), f(1, **{}), caught { f(1, k: 2) }, none, caught { none(k: 1) }, g(1), g(1, 3, 4) { 5 }, method(:f).arity,
          method(:f).parameters, method(:g).parameters, pr.call(1), pr.arity, pr.parameters, caught { pr.call(1, k: 3) },
          caught { key_yield { |a, **nil| a } }, key_yield { |a, **o| [a, o.size] }, Sub.new.f(4) { 1 }, Sub.new.g,
          caught { Sub2.new.g }, caught { Sub3.new.g }, Sub4.new.g, Named.new.g { 2 }]
result
