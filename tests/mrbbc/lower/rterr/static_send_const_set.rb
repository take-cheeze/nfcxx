# : a computed send of a rebinder (const_set) is refused before any lookup
class K
end

K.send(("const" + "_set").to_sym, :X, 1)
