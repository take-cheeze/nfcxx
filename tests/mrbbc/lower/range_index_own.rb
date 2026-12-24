# RANGE_INDEX's assumption broken by an alias of [] in String: the Range is made and passed (ary_operand_core; range_index.rb
# is the path that does not make it).
class String
  def at_range(r) = [:own, r]
  alias [] at_range
end
def cut(s, a, b) = s[a..b]
"abc".at_range(1..2) + cut([1, 2, 3], 1, 2)
