# Array#reverse! and String#reverse! reverse the receiver in place and return it
a = [1, 2, 3, 4]
e = []
s = +"hello"
b = a
r = []
r << a.reverse! << b << e.reverse! << [7].reverse!
r << s.reverse! << s << "".reverse!
r
