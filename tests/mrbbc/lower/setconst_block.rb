# A constant assigned in a block (SETCONST in a block) is a constant of the block's lexical scope (its cref), not of the
# block's self, as CRuby's (Class.new, class_eval and each blocks in class bodies and at the top level).
module Outer
  class Inner
    [1].each { LIST = [1, 2] }
    K = Class.new do
      NAMED = :in_block
      def get = NAMED
    end
    class_eval do
      EVALED = 5
    end
    Holder = Struct.new(:a) do
      SIZE = 3
    end
  end
end
Top = Class.new do
  TOPC = 7
  NESTED = Class.new
end
[1].each { |v| ONE = v }
r = [Outer::Inner::LIST, Outer::Inner::NAMED, Outer::Inner::K.new.get, Outer::Inner::EVALED, Outer::Inner::SIZE, TOPC, ONE,
 Outer::Inner.const_defined?(:NAMED), Top.const_defined?(:TOPC, false), NESTED.name]
r
