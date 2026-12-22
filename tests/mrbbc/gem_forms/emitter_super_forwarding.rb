# `super(a, ...)` and `super(...)` forward the arguments, the keywords and the block (ActionMailer::Parameterized's
# MessageDelivery). The .want is CRuby's.
class Base
  def initialize(*args, **kw, &blk) = @got = [args, kw.to_a, blk ? blk.call : nil]
  attr_reader :got
end
class A < Base
  def initialize(x, y, ...)
    super(x, y, ...)
  end
end
class B < Base
  def initialize(...)
    super(...)
  end
end
result = [A.new(1, 2, 3, 4, k: 5) { "blk" }.got, A.new(1, 2).got, B.new(9, z: 8).got, B.new { "b" }.got]
result
