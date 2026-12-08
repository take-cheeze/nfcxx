a = [1, 4]
a.insert(1, 2, 3)
xs = [10, 20]
a.insert(0, *xs)
a.insert(-1, 99, 100)
a.insert(2)
b = [1]
b.insert(3, :x, :y)
[a, b]
