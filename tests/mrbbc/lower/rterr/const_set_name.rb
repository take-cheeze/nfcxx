# const_set of a name that is not a constant name (CRuby's NameError)
class A; end
A.const_set(:foo, 1)
