# ARG_SHAPES: a self call of a method with a rest parameter binds direct (codegen_arg_shapes.rb, rest_only_callee?).
class ArgShapeRest
  def pack(a, *r)
    r.size * 10 + a
  end

  def run
    [pack(1), pack(1, 2), pack(1, 2, 3, 4)].inspect
  end
end

ArgShapeRest.new.run
