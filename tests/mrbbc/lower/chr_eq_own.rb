# CHR_EQ's assumption broken by a def in Array and an alias in String: include? is the program's, so the character is made and
# passed (ary_operand_core; chr_eq.rb is the path that does not make it).
class Array
  def include?(x) = [:own, x]
end
def inc(l, s, i) = l.include?(s[i])
r = [inc(["a"], "abc", 1), inc([], "abc", 2)]
r[0][1] << "!"
r
