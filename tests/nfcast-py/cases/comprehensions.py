print([x for x in range(5)], [x * y for x in range(3) for y in range(3) if x != y], [[c for c in w] for w in ["ab", "c"]])
print({x: x ** 2 for x in range(4)}, sorted({c for c in "mississippi"}), list(x for x in "hey"))
x = "outer"
print([x for x in range(3)], x)
fns = [lambda: n for n in range(3)]
print([f() for f in fns])
print([(i, j) for i in range(3) for j in range(i)])
matrix = [[1, 2, 3], [4, 5, 6]]
print([[row[i] for row in matrix] for i in range(3)], [v for row in matrix for v in row if v % 2])
print(sum(x for x in range(10) if x % 3 == 0), max((len(w), w) for w in ["a", "bbb", "cc"]))
def scope():
    base = 10
    return [base + i for i in range(3)], {k: base for k in "ab"}, list(base * i for i in range(2))
print(scope())
class C:
    vals = [1, 2, 3]
    doubled = [v * 2 for v in vals]
print(C.doubled)
print([y for x in [[1, 2], [3]] for y in x], [n for n in range(20) if n % 2 if n % 3])
data = [3, 8, 1]
if (m := max(data)) > 5:
    print("max is", m)
print([w.upper() for w in "the quick fox".split() if len(w) > 3])
