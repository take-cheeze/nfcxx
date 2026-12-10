l = [3, 1, 2]
l.append(5); l.extend([7, 0]); l.insert(1, 9); l.remove(9)
print(l, l.pop(), l.pop(0), l.index(2), l.count(2), len(l))
l.sort(); print(l)
l.sort(reverse=True); print(l)
l.reverse(); print(l, l.copy(), l[::-1], l * 2, l + [8])
words = ["banana", "Apple", "cherry", "date"]
print(sorted(words), sorted(words, key=str.lower), sorted(words, key=len, reverse=True), sorted(words, key=lambda w: w[-1]))
pairs = [(1, "b"), (0, "z"), (1, "a")]
print(sorted(pairs), min(pairs), max(pairs, key=lambda p: p[1]))
t = (1, 2, 3, 2)
print(t.count(2), t.index(3), t[1:], t + (4,), 2 in t, len(t), tuple([1]), tuple("ab"))
d = {"b": 2, "a": 1}
d["c"] = 3
print(d, list(d), list(d.keys()), list(d.values()), list(d.items()), d.get("z"), d.get("z", 0), "a" in d, len(d))
print(d.pop("a"), d.setdefault("e", 5), d.setdefault("b", 99), d)
d.update({"x": 1}, y=2); d.update([("w", 0)])
print(d, d.popitem(), d)
print(dict(a=1, b=2), dict([("k", "v")]), dict(zip("abc", range(3))), dict.fromkeys("ab", 0), {**d, "new": 1})
print({k: v * 2 for k, v in [("a", 1), ("b", 2)]}, {x % 3 for x in range(10)} == {0, 1, 2})
s = {3, 1, 2}
s.add(4); s.discard(10); s.remove(1)
print(sorted(s), 2 in s, len(s), sorted(s | {9}), sorted(s & {2, 3}), sorted(s - {2}), sorted(s ^ {3, 7}), {1, 2} <= {1, 2, 3}, set() == set())
print(sorted(set("hello")), sorted({1, 2}.union([3], (4,))), {1, 2}.issubset([1, 2, 5]), {1}.isdisjoint({2}))
nested = [[1, 2], [3, [4, 5]]]
print(nested[1][1][0], [x for row in [[1, 2], [3]] for x in row], [[i * j for j in range(3)] for i in range(3)])
print(list(range(5)), list(range(2, 10, 3)), list(range(5, 0, -2)), range(10)[2], len(range(0, 10, 3)), 5 in range(10), list(range(10)[::3]))
print(list(enumerate("ab")), list(enumerate("ab", 1)), list(zip([1, 2, 3], "xy")), list(reversed([1, 2, 3])), list(reversed(range(3))))
print(list(map(lambda x: x * 2, [1, 2])), list(filter(None, [0, 1, "", "a"])), list(map(pow, [2, 3], [2, 2])), any([0, 1]), all([]), any(x > 2 for x in [1, 3]))
m = [[0] * 3 for _ in range(2)]
m[0][1] = 5
print(m, [1, 2] == [1, 2], [1, 2] < [1, 3], (1, 2) < (1, 2, 0), [[]] * 2)
print(list(d.items())[0], [k for k in {"p": 1, "q": 2}], sorted({"b": 1, "a": 2}.items(), key=lambda kv: kv[1]))
for k, v in {"x": 1}.items():
    print(k, v)
try:
    {}["missing"]
except KeyError as e:
    print("KeyError", e, repr(e))
try:
    [][0]
except IndexError as e:
    print("IndexError", e)
try:
    hash([])
except TypeError as e:
    print("TypeError", e)
dd = {1: "a"}
try:
    for k in dd:
        dd[k + 1] = "b"
except RuntimeError as e:
    print("RuntimeError", e)
print(isinstance([], list), isinstance(1, (str, int)), isinstance(True, int), type(1.5).__name__, type({}) is dict, type("") == str)
