# A Symbol that Marshal.load makes may name nothing the program names: the send by it is refused, not a NoMethodError.
# (marshal_symbol_method.rb: a name that only a definition has.)
name = Marshal.load("\x04\x08:\x13" + "only" + "_from" + "_data")
[name.to_s.size, Object.new.send(name)]
