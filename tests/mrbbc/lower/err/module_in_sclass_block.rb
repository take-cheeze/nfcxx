# A `module` in a block of a `class << self` body is refused: the body takes no MODULE (and the block's lexical scope, the singleton
# class, has no static class the lowering can name); a module in any other block is lowered: lower/module_in_block.
class Cfg
  class << self
    [1].each do
      module InSingleton
      end
    end
  end
end
