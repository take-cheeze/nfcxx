# shims: 0
# derived "*" is refused (a rest argument): no row, so the send dispatches
class Calc
end
Calc.new.spread(1, 2)
