- mrbbc: a class or module opened as `class A::B` (or `module A::B::C`) at the top level reads unqualified constants with
  CRuby's cref, `A::B` and then the top level. Before, its methods raised NameError for the class's own constants. An exception
  raised or made without a message (`raise Klass`, `raise Klass, nil`, `Klass.new`) now has the class's name as its message
  and `to_s`, where it had an empty message and an unlowered `to_s`.
