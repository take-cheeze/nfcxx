s = "held"
w = WeakRef.new(s)
a = w.weakref_alive?
v = w.__getobj__
[a, v, v.equal?(s)]
