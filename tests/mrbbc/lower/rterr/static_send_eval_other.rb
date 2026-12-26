# one class's own eval does not open Kernel's to a computed send
class Client
  def eval(script)
    script
  end
end
class Other
end
def go(o, name)
  o.send(name, "1 + 1")
end
Client.new.eval("1")  # (a name the program writes: --prune-uncalled keeps the method)
go(Client.new, "ev#{:al}")
go(Other.new, "ev#{:al}")
