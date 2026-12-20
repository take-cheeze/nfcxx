# shims: 1
# derived "|i" (arity 1): the send with one argument is direct; the send with none has fewer arguments than the row's arity, so
# it dispatches
class Calc
end
Calc.new.scale(3) + Calc.new.scale
