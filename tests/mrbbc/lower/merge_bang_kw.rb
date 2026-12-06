# Hash#merge! with keyword pairs: the pairs are set into the receiver, which is the value
h = { a: 1 }
r = []
r << h.merge!(b: 2, c: 3) << h
r << h.merge!(a: 10).equal?(h) << h
kw = { d: 4 }
r << h.merge!(**kw) << h
r
