# super in a define_method body (the method's own superclass method, in CRuby) is not lowered yet
class Base
  def size
    1
  end
end
class Derived < Base
  define_method(:size) { super() + 1 }
end
Derived.new.size
