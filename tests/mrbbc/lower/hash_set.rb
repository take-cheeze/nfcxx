h = { a: 1 }
x = h
key = "name"
r = (h[key] = [2])
key << "!"
h[:a] = 3
[x, h["name"], r, key]
