# shims: 1
# derived "ii" with an unproven receiver: add is one row of its name, so the send is guarded by Calc's class word and calls
# the row's entry point when the receiver is a Calc
class Calc
end
def sum_of(o)
  o.add(1, 2)
end
sum_of(Calc.new)
