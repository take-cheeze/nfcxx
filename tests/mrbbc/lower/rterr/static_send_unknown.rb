# : a computed send of a name the program does not use is refused
class K
end

K.new.send(("zz" + "top").to_sym)
