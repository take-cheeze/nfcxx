# A Symbol that Marshal.load makes may name nothing the program names. The program left no method's name out of its tables, so
# the send by it is a NoMethodError, as in CRuby. (marshal_symbol_method.rb: a name that only a definition has, which a program
# without the names' texts refuses.)
name = Marshal.load("\x04\x08:\x13" + "only" + "_from" + "_data")
[name.to_s.size, Object.new.send(name)]
