# STR_EQ_INLINE's closed-world assumption broken by redefining String#==: both == and != must call the program's String#==
# even for identical pointers, empty strings, length mismatches, and byte mismatches.
class String
  def ==(o)
    o.is_a?(String) ? (bytesize == o.bytesize) : :custom
  end
end

def eq(a, b) = a == b
def ne(a, b) = a != b
def eq_branch(a, b) = a == b ? :y : :n
def ne_branch(a, b) = a != b ? :y : :n

s = "abc"
pairs = [
  [s, s],
  ["abc", "xyz"],
  ["ab", "abc"],
  ["", ""],
  ["a", "b"],
  ["abc", 123],
]
p pairs.map { |a, b| [eq(a, b), ne(a, b), eq_branch(a, b), ne_branch(a, b)] }
