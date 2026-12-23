# ISA_INLINE for a class's ===: `when Array`, `when String` and `when Hash` are decided inline for an Array, String, Hash,
# a small Integer and a program object; other values ask the runtime. A constant of the name in a scope the read sees is
# the program's (when_core_class_own.rb has a class with its own ===).
class Stack < Array; end
class Name < String; end
class Plain; end
P = Struct.new(:a)
module Shapes
  class Array; end
  String = Struct.new(:t)
  def self.kind(x)
    case x
    when Array then :shapes_array
    when String then :shapes_string
    when Hash then :hash
    else :none
    end
  end
end
def kind(x)
  case x
  when Array then :array
  when String then :string
  when Hash then :hash
  when Integer then :integer
  when nil then :nil
  else :other
  end
end
vals = [[], [1], "s", {}, 1, 2, 2**70, 1.5, :sym, nil, true, 1..2, Stack.new, Name.new("n"), Plain.new, P.new(1),
        Shapes::Array.new, Shapes::String.new("t"), Array, ->(x) { x }]
[vals.map { |v| kind(v) }, vals.map { |v| Shapes.kind(v) }, vals.map { |v| [Array === v, String === v, Hash === v] },
 Array === BasicObject.new, String === BasicObject.new]
