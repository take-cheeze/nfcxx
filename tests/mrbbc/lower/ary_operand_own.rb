# ARY_OPERAND's assumption broken by defs in the core classes: key? and member? of a Hash are the program's, so the array is
# made and passed (ary_operand_core; ary_operand.rb is the path that does not make it).
class Hash
  def key?(k) = [:own, k]
  def member?(k) = [:mem, k]
end
def k(h, a) = h.key?([a, 2])
def m(h, a) = h.member?([a, 2])
h = {[1, 2] => 3}
r = [k(h, 1), m(h, 5)]
r
