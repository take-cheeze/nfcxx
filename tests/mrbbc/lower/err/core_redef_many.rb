# CORE_REDEF: every redefinition is named, each once, in the program's order: a core module's own method (Enumerable#map),
# every object's (Kernel#puts, Object#to_s), a nested core class's (Enumerator::Lazy#first) and a core exception class's, which
# has Exception's (RuntimeError#message). The new names among them (Enumerable#pairs, Object#shown) are not.
module Enumerable
  def pairs = each_slice(2).to_a
  def map = 1
end
module Kernel
  def puts(*) = nil
end
class Object
  def shown = inspect
  def to_s = "obj"
end
class Enumerator
  class Lazy
    def first = 0
  end
end
class RuntimeError
  def message = "mine"
end
module Enumerable
  def map = 2
end
1
