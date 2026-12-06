# class_variable_get of a name that is not a class variable name (CRuby's NameError)
class A; end
A.class_variable_get(:foo)
