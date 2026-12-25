# CHR_LOCAL and STR_ARG off: the program's own String#[] and start_with? see the Strings.
class String
  alias old_aref []
  def [](*a)
    $seen = a
    old_aref(*a)
  end
  def start_with?(x)
    x << "?"
    x
  end
end
def f(s, i)
  c = s[i]
  return :a if c == "a"
  c
end
p f("abc", 0), $seen, f("abc", 1), $seen
def g(s) = s.start_with?("lit")
p g("literal"), g("literal")
