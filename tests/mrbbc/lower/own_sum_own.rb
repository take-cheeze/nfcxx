# OWN_SUM's assumption broken: String#+ is the program's and keeps the Strings it is given and gives, so none of them may change
# (ary_operand_core; own_sum.rb is the path that appends).
KEPT = []
class String
  alias plus +
  def +(o)
    KEPT << self
    r = plus(o)
    KEPT << r
    r
  end
end
def par(x) = "(" + x + "," + x + ")"
[par("a"), KEPT]
