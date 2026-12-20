# A short-name include in a nested class resolves through the lexical scope (Ruby's cref lookup: A::B, then A, then the
# top level). M is defined once, as A::M, so the include is static: B's sends of hi bind direct (the stderr count).
module A
  module M
    def hi = :hi
  end
  class B
    include M
    def go = hi
  end
end
b = A::B.new
[b.hi, b.go]
