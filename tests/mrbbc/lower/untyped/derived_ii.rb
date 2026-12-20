# shims: 1
# derived "ii": Calc.new is an instance of Calc, so add binds to its derived row (int64_t, int64_t) and each argument is a
# small Integer (the fact the row's types require)
class Calc
end
Calc.new.add(3, 4)
