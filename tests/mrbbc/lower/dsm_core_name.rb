class Foo
  def hi; 1; end
end
class Bar
  def hi; 2; end
end
def build(klass)
  klass.define_singleton_method :instance_method do |name|
    raise ArgumentError, "x" unless name == :hi
    :custom
  end
  klass
end
build(Foo)
[Bar.instance_method(:hi).class, Foo.instance_method(:hi), Bar.new.hi]
