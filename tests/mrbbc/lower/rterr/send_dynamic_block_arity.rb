class NamedIteration
  def visit(a)
    yield a
  end
end
def dynamic_call(target, name, &block)
  target.__send__(name, &block)
end
dynamic_call(NamedIteration.new, :visit) { 42 }
