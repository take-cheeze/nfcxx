# Post-splat destructuring fixtures (a, *b, c = x and a, c, *b, d = x), compared with CRuby.
module Pst
  def self.split_tail(x)
    a, *b, c = x
    [a, b, c]
  end

  def self.split_pre(x)
    a, c, *b, d = x
    [a, c, b, d]
  end
end
