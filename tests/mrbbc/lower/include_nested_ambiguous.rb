# A short-name include in a nested class whose name M is defined twice (the top level's M and A::M): the lookup from
# A::B finds A::M, but which M the include gets depends on the constants the program defines, so the scan refuses it
# and the sends of B keep their lookup. A binding of hi to the top level's M would give :top.
module M
  def hi = :top
end
module A
  module M
    def hi = :am
  end
  class B
    include M
    def go = hi
  end
end
b = A::B.new
[b.hi, b.go]
