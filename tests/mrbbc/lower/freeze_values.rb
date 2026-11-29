a = [1]
b = a
h = { a: 1 }
s = "hello"
t = s
r = [a.freeze == a, b.frozen?, h.freeze.frozen?, s.freeze == s, t.frozen?, s.freeze.freeze.frozen?]
r + [nil.freeze.frozen?, true.freeze.frozen?, false.freeze.frozen?, 1.freeze.frozen?, :x.freeze.frozen?, 1.5.freeze.frozen?, /a/.freeze.frozen?]
