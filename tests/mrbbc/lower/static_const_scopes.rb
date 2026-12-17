# Nested lexical scopes: the innermost cref that defines the name wins, `module A::C` has A::C only, a module reopened
# later defines a constant the earlier body read from outside.
X = :top
module A
  X = :a
  module B
    def self.x = X
  end
end
module A
  module B
    Y = X
    def self.y = Y
  end
end
module A::C
  def self.x = X
end
module A
  module B
    X = :b
  end
end
module Deep
  LEVEL = 0
  module One
    LEVEL = 1
    module Two
      def self.level = LEVEL
    end
    def self.level = LEVEL
  end
  module One
    module Two
      LEVEL = 2
    end
  end
  def self.level = LEVEL
end
class Base
  BASE_C = :base
  def base_c = BASE_C
end
class Derived < Base
  def derived_c = BASE_C
end
[A::B.x, A::B.y, A::C.x, Deep::One::Two.level, Deep::One.level, Deep.level, Derived.new.base_c, Derived.new.derived_c]
