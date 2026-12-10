# if/elif/else, while/else, for/else, break/continue, pass, nested loops, assert, del
for i in range(10):
    if i % 3 == 0:
        print("fizz", i)
    elif i % 3 == 1:
        continue
    else:
        pass
    if i > 7:
        break
else:
    print("not reached")
n = 0
while n < 5:
    n += 1
    if n == 10:
        break
else:
    print("while else", n)
for x in []:
    pass
else:
    print("empty for else")
total = 0
for i in range(4):
    for j in range(4):
        if j > i:
            break
        total += i * j
print("total", total)
a, b = 1, 2
a, b = b, a
print(a, b)
(c, d), e = (3, 4), 5
first, *rest = [1, 2, 3, 4]
*init, last = "abc"
h, *mid, t = range(5)
print(c, d, e, first, rest, init, last, h, mid, t)
x = y = z = 7
print(x, y, z)
lst = [1, 2, 3, 4, 5]
lst[1] = 20
lst[2:4] = ["a", "b", "c"]
del lst[0]
print(lst)
d = {"k": 1}
d["k"] += 1
d["j"] = 5
del d["k"]
print(d)
v = 3
del v
try:
    v
except NameError as e:
    print("NameError", e)
assert 1 + 1 == 2
try:
    assert 1 > 2, "math broke"
except AssertionError as e:
    print("assert:", e)
print(1 if True else 2, "yes" if [] else "no", 0 or "default", 5 and 6, None or 0 or "")
print(not 1, not [], [] or [1], (1 and 0) or 7)
i = 0
while True:
    i += 1
    if i < 3:
        continue
    break
print("i", i)
