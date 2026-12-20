# the singleton class of a singleton class is not lowered (the closed world's NotImplementedError)
class Foo; end
Foo.singleton_class.singleton_class
