# ARG_SHAPES: a self call of a rest method with too few arguments raises the callee's ArgumentError (the direct form binds it).
class ArgShapeArity
  def need(a, *r)
    a + r.size
  end

  def run
    need
  end
end

ArgShapeArity.new.run
