class Foo; def self.hello = 1; end
sf = Foo.singleton_class
sf.undef_method :hello
[Foo.respond_to?(:hello), sf.method_defined?(:hello), (Foo.hello rescue :nm)]
