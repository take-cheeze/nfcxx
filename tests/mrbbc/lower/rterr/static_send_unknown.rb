# : a computed send of a name that no method of the program has is a NoMethodError, when the program keeps every name (--sym-names)
class K
end

K.new.send(("zz" + "top").to_sym)
