# shims: 1
# untyped unproven receiver: a parameter of unknown class, so the send tests for Vec's exact class (the class word) and calls
# len directly; any other receiver takes the dispatch
class Vec
end
def ask(o)
  o.len
end
ask(Vec.new)
