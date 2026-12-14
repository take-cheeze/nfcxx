# ARG_SHAPES: a self call of a method with a &blk parameter binds direct; a call without a block passes nil.
class ArgShapeBlockParam
  def maybe(x, &b)
    b ? b.call(x) : -1
  end

  def run
    [maybe(5) { |v| v + 1 }, maybe(5), maybe(7) { |v| v * 3 }].inspect
  end
end

ArgShapeBlockParam.new.run
