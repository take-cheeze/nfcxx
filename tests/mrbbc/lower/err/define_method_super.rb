# super() in a define_method body made in a class body is not lowered: mrbc compiles a zsuper there (CRuby's RuntimeError) as
# it compiles super() (a call of the superclass method), so the bytecode does not tell them apart
class Base
  def size
    1
  end
end
class Derived < Base
  define_method(:size) { super() + 1 }
end
Derived.new.size
