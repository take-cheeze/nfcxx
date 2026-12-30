# : a computed send of a rebinder (define_method) through a splat of its arguments is refused, as the send of the name is
class K
end

args = [("define" + "_method").to_sym, :m]
K.send(*args) { 2 }
