# : a computed send of a name the program does not use that no method answers is a NoMethodError
class K
end

K.new.send(("zz" + "top").to_sym)
