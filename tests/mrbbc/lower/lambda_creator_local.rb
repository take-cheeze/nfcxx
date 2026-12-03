# A lambda reads and writes a local of the method that made it, after the method returned.
def mk(a)
  c = a * 2
  lambda { c += 1; c }
end

f = mk(5)
f.call
f.call
