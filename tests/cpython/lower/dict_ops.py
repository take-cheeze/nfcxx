d = {"a": 1, "b": 2}
d["c"] = 3
d["a"] += 10
del d["b"]
e = dict(x=1, y=2)
e.update({"z": 3}, w=4)
f = dict([(1, "one"), (2.0, "two")])
keys = []
for k in d:
    keys.append(k)
total = 0
for k, v in d.items():
    total += v
m = {**d, "q": 9}
result = (d, len(d), "a" in d, "b" not in d, d.get("zz", -1), d.get("a"), e, f, f[1.0], f[True], keys, total,
          list(d.keys()), list(d.values()), d.items(), d.pop("c"), d, e.setdefault("v", 0), e, m, d == {"a": 11},
          sorted(e), sorted([3, 1, 2], reverse=True), list(reversed([1, 2, 3])), any([0, 0, 1]), all([]), d.copy())
