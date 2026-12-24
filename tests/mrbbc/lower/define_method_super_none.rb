# super() in a define_method body made in a class body, and in a block of it: the superclass method with no arguments
class Base
  def size(n = 1)
    n
  end
end
class Derived < Base
  define_method(:size) { super() + 1 }
end
class Deeper < Base
  define_method(:size) { [10].map { |x| super() + x } }
end
[Derived.new.size, Deeper.new.size]
