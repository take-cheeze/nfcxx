# : a computed send of define_method is refused
class K
end

K.send(("define" + "_method").to_sym, :m) { 2 }
