mrbbc: `super` in a method of an Array or Hash subclass, or of a module it includes or prepends, runs the core class's builtin, and `Array#initialize` takes its arguments; it raised `NoMethodError`.
