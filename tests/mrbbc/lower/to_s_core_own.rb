# A program's to_s on a core class, where a builtin makes a String of a value (mruby's mrb_obj_as_string): an interpolation
# and Array#join send to_s to nil, true, false and a Float, so the program's method answers; an Integer's digits and a
# Symbol's name are taken without a send, so a program's Integer#to_s and Symbol#to_s answer only a call of to_s.
sym = :s
before = ["#{nil}|#{true}|#{1}|#{sym}", [nil, 1, :s, true].join(",")]
class NilClass
  def to_s = "NIL"
end
class TrueClass
  def to_s = "YES"
end
class Integer
  def to_s = "int"
end
class Symbol
  def to_s = "sym"
end
n = nil
out = [before, "#{n}", "#{nil}", "a#{n}b#{true}c", n.to_s, "a#{1}", 1.to_s, "#{sym}", sym.to_s, [1, 2].join("-"), [nil, 1, :s, true].join(","),
 [[nil], [3]].join("/"), "#{false}", [n].join, "x" + n.to_s]
out
