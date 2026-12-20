# shims: 0
# derived "ii": a Float argument is not an int64_t, so the send dispatches (its native hook call stays in the IR)
class Calc
end
Calc.new.add(3, 4.5)
