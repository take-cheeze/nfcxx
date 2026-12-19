# --sym-ids: a computed send is checked against the ROM symbol table (the module has no table of static names)
class Box
  def peek(n = 0) = "box #{n}"
end
def call_it(o, name, n)
  o.send(name, n)
rescue NotImplementedError => e
  e.message
end
b = Box.new
puts call_it(b, :peek, 1)
puts call_it(b, ["pe", "ek"].join.to_sym, 2)
puts call_it(b, "pe" + "ek", 3)
puts call_it(b, ["no", "where"].join, 4)
