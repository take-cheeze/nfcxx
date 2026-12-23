# ISA_INLINE and CORE_CONSTS hold only for the core constant: a constant of the name that the program defines in a scope
# the read sees is the program's, a class with its own is_a? answers for itself, and a reopened core class is still the
# core class.
module Shapes
  String = Struct.new(:text)
  class Array; end
  Hash = Class.new
  def self.tests(v) = [v.is_a?(String), v.is_a?(Array), v.is_a?(Hash), v.kind_of?(String)]
  def self.consts = [String.name, Array.name, Hash.name, Integer.name]
end
class Liar
  def is_a?(c) = c == Array
  def kind_of?(c) = c == String
end
class String
  def shout = upcase + "!"
end
module Deep
  Integer = 5
  module Inner
    def self.read = [Integer, Float.name, Symbol.name]
  end
end
def tests(v) = [v.is_a?(String), v.is_a?(Array), v.is_a?(Hash), v.kind_of?(String)]
vals = ["s", [1], { a: 1 }, 3, Shapes::String.new("t"), Shapes::Array.new, Shapes::Hash.new, Liar.new]
[vals.map { |v| Shapes.tests(v) }, vals.map { |v| tests(v) }, Shapes.consts, Deep::Inner.read, "s".shout, String.name,
 [Array, Hash, Integer, Float, Symbol, NilClass, Range, Proc, Object, Comparable, Kernel, StandardError].map(&:name)]
