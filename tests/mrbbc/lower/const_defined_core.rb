# const_defined? of Object finds the core classes (they are in no constant list), directly and through a class's
# superclass chain; a program constant and a missing name as before.
class Mine
  X = 1
end
r = [Object.const_defined?(:StandardError), Object.const_defined?(:String), Object.const_defined?("Hash", false),
     Mine.const_defined?(:Array), Mine.const_defined?(:Array, false), Mine.const_defined?(:X),
     Object.const_defined?(:Mine), Object.const_defined?(:NotThere)]
r
