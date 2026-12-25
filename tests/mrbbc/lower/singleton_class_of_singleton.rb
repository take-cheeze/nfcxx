# the singleton class of a singleton class is a class of its own
class Foo; end
Foo.singleton_class.singleton_class.inspect
