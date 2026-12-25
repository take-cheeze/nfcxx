# frozen_string_literal: true

# UnboundMethods of core methods: their parameter lists are CRuby's (ActiveSupport's delegate writes its methods from them)
[[Integer, :to_f], [Integer, :ceildiv], [Integer, :times], [Float, :round], [Array, :first], [Array, :each], [String, :sub],
 [Hash, :fetch], [Symbol, :to_proc], [Range, :step], [Time, :+], [Module, :name]].each do |klass, name|
  m = klass.public_instance_method(name)
  p [klass, name, m.name, m.parameters, m.arity]
end
begin
  Integer.public_instance_method(:nothing_here)
rescue NameError => e
  p e.message
end
p Integer.public_instance_method(:to_f).bind_call(3), Array.instance_method(:first).bind_call([4, 5])
