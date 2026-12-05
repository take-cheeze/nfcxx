class NamedIteration
  def hidden
    yield
  end
  private :hidden
end
def dynamic_public(target, name, &block)
  target.public_send(name, &block)
end
dynamic_public(NamedIteration.new, :hidden) { 42 }
