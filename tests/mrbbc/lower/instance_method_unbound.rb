# Module#instance_method and public_instance_method, Method#unbind, UnboundMethod#bind and bind_call
class Foo
  def bar(a, b = 1) = [a, b, self.class]
  def baz = :baz
  private def hidden = :hidden
end
class Sub < Foo; end
module Mix
  def mixed(x) = [x, :mixed]
end
class Foo; include Mix; end
um = Foo.instance_method(:bar)
miss = begin; Foo.public_instance_method(:nope); rescue NameError => e; e.class; end
priv = begin; Foo.public_instance_method(:hidden); rescue NameError => e; e.class; end
wrong = begin; um.bind(Object.new); rescue TypeError => e; e.class; end
[um.class, um.arity, um.parameters, um.name, um.owner, um.bind(Sub.new).call(5), um.bind_call(Foo.new, 7, 8),
 Foo.public_instance_method(:baz).bind_call(Sub.new), Foo.instance_method(:hidden).bind_call(Foo.new),
 Foo.instance_method(:mixed).bind_call(Foo.new, 3), Foo.new.method(:baz).unbind.class, Foo.new.method(:bar).unbind.bind(Sub.new).call(1), miss, priv, wrong,
 um.dup.bind_call(Foo.new, 2), Foo.new.method(:baz).clone.call]
