# OWN_SUM's assumption broken for arrays: the + of this receiver is the program's and gives an Array that it keeps, so a sum that
# starts with it never appends (own_sum_ary.rb is the path that does; a program's own Array#+ turns the rule off, which run.sh
# checks in the IR).
KEPT = []
class Keep
  def initialize(a) = @a = a
  def +(o)
    KEPT << o << @a
    @a
  end
end
def three(l, x) = l + x + [9] + x
def right(l, x) = l + [x] + [8] + [x]
def mixed(a, l) = [a] + (l + [a]) + [a] + (l + [a])
def far(a, l) = [a, 8].include?((l + [a]).size + 7)
k = Keep.new([0])
x = [3]
r = [three(k, x), right(k, 5), mixed(4, k), far(1, k), k + 1, x, KEPT.size, KEPT]
r
