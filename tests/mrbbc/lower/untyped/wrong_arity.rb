# shims: 0
# refused: dot takes one argument (its table row's arity), so a send of two is dispatched and raises ArgumentError there
class Vec
end
Vec.new.dot(1, 2)
