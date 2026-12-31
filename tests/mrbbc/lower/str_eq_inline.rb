# STR_EQ_INLINE: inline fast path for String#== and String#!= of two Strings when closed-world analysis proves String#== and
# String#!= are the core's own (ary_operand_core). Covers same pointer, empty, 1-byte, 2-byte, length mismatch, first/last/middle
# byte mismatch, String subclasses (as receiver and rhs), non-String operands, and user classes overriding == (including self == self).
class MyStr < String
  def ==(o) = :sub_eq
  def !=(o) = :sub_ne
end

class NeverEq
  def ==(o) = false
  def !=(o) = true
end

def eq(a, b) = a == b
def ne(a, b) = a != b
def eq_branch(a, b) = a == b ? :y : :n
def ne_branch(a, b) = a != b ? :y : :n

same = "word_42"
sub = MyStr.new("abc")
nev = NeverEq.new

pairs = [
  [same, same],
  ["", "" + ""],
  ["a", "a" + ""],
  ["a", "b" + ""],
  ["ab", "a" + "b"],
  ["ab", "a" + "c"],
  ["ab", "b" + "b"],
  ["abc", "ab" + "c"],
  ["abc", "ab" + "d"],
  ["abc", "a" + "xc"],
  ["word_70", "word_" + "70"],
  ["word_70", "word_" + "71"],
  ["word_10", "word_" + "20"],
  ["word_10", "changed_10"],
  ["x" * 50, "x" * 49 + "x"],
  ["x" * 50, "x" * 49 + "y"],
  ["x" * 50, "x" * 25 + "y" + "x" * 24],
  ["abc", nil],
  ["abc", false],
  ["abc", true],
  ["abc", 1],
  ["abc", :abc],
  [nil, "abc"],
  [false, "abc"],
  [1, 1],
  [1, 2],
  [1.0, 1.0],
  [1.0, 2.0],
  [sub, "abc"],
  [sub, MyStr.new("abc")],
  ["abc", sub],
  ["abd", sub],
  [nev, NeverEq.new],
]

p pairs.map { |a, b| [eq(a, b), ne(a, b), eq_branch(a, b), ne_branch(a, b)] }
