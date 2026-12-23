# method_defined?, respond_to? and instance_methods of the core classes, by names the program has as symbols and by ones
# it makes at run time: the whole mrbbc_core_methods answers
down = "down" + "case"
p [String.method_defined?(:upcase), String.method_defined?(down), Integer.method_defined?(:upcase),
   "a".respond_to?(down), 5.respond_to?(:times), 5.respond_to?(down), String.instance_methods(false).include?(:swapcase),
   Integer.instance_methods.include?(:between?)]
