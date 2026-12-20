# shims: 0
# derived "f": an Integer argument is not a Float fact, so the send dispatches (mrb_as_float takes the Integer at run time)
class Calc
end
Calc.new.half(2)
