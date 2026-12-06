# class_variable_get of a class variable that is not set (CRuby's NameError)
class A; end
A.class_variable_get(:@@nope)
