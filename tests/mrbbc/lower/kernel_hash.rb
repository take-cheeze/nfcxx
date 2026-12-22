# Kernel#Hash: nil and [] are {}, a Hash is itself, other values raise TypeError. The .want is CRuby's.
def conv(x) = Hash(x).to_a
def err(x)
  Hash(x)
rescue TypeError => e
  e.message
end
h = { a: 1 }
result = [conv(nil), conv([]), conv(h), Hash(h).equal?(h), err(1), err("s"), err([1]), Kernel.Hash(nil).size]
result
