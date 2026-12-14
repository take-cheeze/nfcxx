# Too few arguments must stay on checked dispatch even with --direct-static-sends.
class ArgShapeArity
  def need(a, *r)
    a + r.size
  end

  def run
    need
  end
end

ArgShapeArity.new.run
