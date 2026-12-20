# respond_to? of a Method and an UnboundMethod (uri's `TO_S.respond_to?(:bind_call)`)
class K
  def hi = 1
end
um = K.instance_method(:hi)
m = K.new.method(:hi)
[um.respond_to?(:bind_call), um.respond_to?(:call), m.respond_to?(:call), m.respond_to?(:bind_call), um.respond_to?(:nope), Kernel.instance_method(:to_s).respond_to?(:bind_call)]
