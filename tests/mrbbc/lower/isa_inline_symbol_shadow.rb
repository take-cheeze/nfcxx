# ISA_INLINE holds for the core Symbol only: a constant of the name that the program defines in a scope the read sees is the
# program's, a Symbol's own kind_of? answers for it (the reopened class is still the core class, and its is_a? the
# builtin), and a class with its own is_a? answers for itself.
module Marks
  class Symbol; end
  def self.tests(v) = [v.is_a?(Symbol), v.kind_of?(Symbol), Symbol === v]
end
module Words
  Symbol = Struct.new(:text)
  def self.tests(v) = [v.is_a?(Symbol), Symbol === v]
end
class Symbol
  def kind_of?(c) = c == String
  def shout = to_s.upcase
end
class Liar
  def is_a?(c) = c == Symbol
end
def tests(v) = [v.is_a?(Symbol), v.kind_of?(Symbol), v.kind_of?(String), v.is_a?(Integer), Symbol === v]
vals = [:a, 3, "s", Marks::Symbol.new, Words::Symbol.new("t"), Liar.new]
[vals.map { |v| Marks.tests(v) }, vals.map { |v| Words.tests(v) }, vals.map { |v| tests(v) }, :a.shout, Symbol.name,
 Marks::Symbol.name, Words::Symbol.name]
