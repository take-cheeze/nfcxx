# shims: 0
# derived "f": the Float argument's fact proves a Float, but at this specialized site the Float may be held unboxed and no guard
# boxes it for the call, so the send dispatches (the lowering prints a note on stderr)
class Calc
end
Calc.new.half(2.5)
