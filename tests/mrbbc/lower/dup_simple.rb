a = [1, 2]
b = a.dup
c = a.clone
b.push(3)
s = "xy"
t = s.dup
t << "z"
[a, b, c, s, t]
