# CORE_REDEF (--refuse-core-redef, core_redef_def.flags): the closed world refuses a program that defines a core class's method
# again. Array#[] is the core's; second is a new method, which alone would be taken (core_redef_new.rb). Without the switch the
# program is lowered, and its own [] runs for an index that is no Integer (elem_facts_open_array.rb, reopen_ary_index_call.rb).
class A
  def name = "A"
end

class Array
  def second = self[1]
  def [](i) = i == 0 ? "zero" : first
end

class Box
  attr_reader :a
  def initialize = @a = [A.new, A.new]
  def at(i) = @a[i]
end

b = Box.new
b.at(1).name
