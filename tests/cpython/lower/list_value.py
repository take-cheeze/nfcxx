a = [1, 2]
a.append(3)
a += [4, 5]
b = a[1:4]
a[0] = 10
a[1:3] = [7]
x, y = b[0], b[-1]
result = (a, b, x, y, len(a), sum(a), min(a), max(b), list(range(3)), [1, 2] * 2, a.pop(), a)
