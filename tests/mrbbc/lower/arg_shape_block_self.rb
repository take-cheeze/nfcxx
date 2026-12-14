# ARG_SHAPES: a self call with a literal block binds direct, with the block passed on (codegen_arg_shapes.rb, the SENDB shape).
class ArgShapeBlock
  def twice(n)
    yield n
    yield n + 1
  end

  def run
    total = 0
    twice(3) { |x| total += x * 2 }
    total
  end
end

ArgShapeBlock.new.run
