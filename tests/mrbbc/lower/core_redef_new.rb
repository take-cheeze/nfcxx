# CORE_REDEF: what the closed world still takes of a program that opens a core
# class. A method of a new name (Array#second,
# String#shout and its alias, Integer#double, Kernel#twice, Enumerable#total, a singleton method) redefines nothing; a subclass
# overrides (Stack#first); a class of a core name in the program's own module is another class (Own::Array, and Own::SyntaxError written
# in one piece with a superclass from the top); and a def of the main program reopens nothing (test is one of Kernel's functions).
class Array
  def second = self[1]
end
class String
  def shout = upcase + "!"
  alias loud shout
  alias_method :louder, :shout
end
class Integer
  def double = self * 2
  def self.answer = 42
end
module Kernel
  def twice(x) = x * 2
end
module Enumerable
  def total = inject(0) { |a, b| a + b }
end
class Stack < Array
  def first = "top"
end
module Own
  class Array
    def initialize = @n = 3
    def size = @n
    def [](i) = i * 2
    def first = self[5]
  end
end
class Own::SyntaxError < ::RuntimeError
  def initialize(line = 7) = super("line #{line}")
end
def test(x) = x + 1
s = Stack.new
s << 1
o = Own::Array.new
r = [[4, 5].second, [4, 5][1], [4, 5].first, "a".shout, "b".loud, "c".louder, 4.double, Integer.answer, twice(4), [1, 2, 3].total]
r + [s.first, s[0], o.size, o[4], o.first, test(1), [1, 2].size, Own::SyntaxError.new.message]
