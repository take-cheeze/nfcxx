# shims: 0
# a registration (MRB_ARGS_REQ(2)) that disagrees with the format "i" is refused: no row, so the send dispatches
class Calc
end
Calc.new.mismatch(1, 2)
