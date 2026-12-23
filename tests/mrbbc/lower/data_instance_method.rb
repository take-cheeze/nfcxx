# Data.instance_method(:initialize) (psych/visitors/to_ruby.rb keeps it in a constant): the method object, by its name
INIT = Data.instance_method(:initialize)
[INIT.name, INIT.class]
