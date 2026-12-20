# shims: 0
# refused: the program makes len private itself (visibility_names), so a send of it is dispatched; the lowering's IR check only
# (CRuby runs this with NoMethodError, which the program's own private call would raise)
class Vec
end
def ask(o)
  o.len
end
ask(Vec.new)
private :len
