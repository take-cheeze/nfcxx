class Encodable
  def force_encoding(name)
    name
  end
end
result = ['text'.respond_to?(:force_encoding), ''.respond_to?('force_encoding'),
  1.respond_to?(:force_encoding), Object.new.respond_to?(:force_encoding),
  String.respond_to?(:force_encoding), Encodable.new.respond_to?(:force_encoding)]

result
