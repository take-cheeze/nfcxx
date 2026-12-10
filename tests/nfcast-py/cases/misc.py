# odds and ends: imports, names, unpacking in loops, slices, formatting corners
print(__name__)
try:
    import no_such_module
except ImportError as e:
    print(type(e).__name__, e)
for i, (a, b) in enumerate([(1, 2), (3, 4)]):
    print(i, a + b)
for k, v in sorted({"z": 26, "a": 1}.items()):
    print(k, v)
x = list(range(10))
x[::2] = [0] * 5
del x[1:3]
print(x, x[-3:], x[:-7], x[100:], x[::-3])
s = "abcdefgh"
print(s[-100:3], s[5:1:-1], s[::-2], s[2:2], s[1:-1:3])
print(1_000_000, 0x_ff, 0o17, 0b1010, 1e3, .5, 5., 1_0.5)
print(int("1_000"), int(" 42 "), int("-0x10", 16), float(" 2.5e3 "), int(True), float(False))
print("%.3s|%5.1f|%-6d|%+.2e|%o|%X|%c|%r" % ("abcdef", 3.14159, 42, 12345.678, 8, 255, 65, "q"))
print("{:>8.3f}|{:<8}|{:^8}|{:08d}|{:,.2f}|{:x}|{:#b}|{:.0%}".format(2.71828, "ab", "mid", -42, 1234567.891, 255, 5, 0.256))
print(f"{'left':<6}|{'right':>6}|{12:+05d}|{3.0:g}|{1e-7:g}|{123456789:,}|{0.5:.1%}")
def kw(a, *, b):
    return a, b
print(kw(1, b=2), (lambda: 7)(), (lambda x, y=2: x * y)(3))
items = [("b", 2), ("a", 2), ("c", 1)]
print(sorted(items, key=lambda t: t[1]), sorted(items, key=lambda t: t[1], reverse=True))
print(max([], default="empty"), min([3, 1], default=0), max("apple", "pear", key=len), min(5, 3, key=lambda v: -v))
print(divmod(17, 5), divmod(-17, 5), divmod(17.5, 5), abs(-0.0), round(-0.5), round(0.5), round(1.5))
print(sum([[1], [2]], []), sum(range(5), 10), list(zip()), list(zip([1], [2], [3])))
print(str(1e100), str(1.0e-10), 1 / 7, 2 / 3, 10 / 4, 1e15 + 0.3, 123.0, -1.5e-300, 0.1 * 3)
print(repr(""), repr("'"), repr('"'), repr("\\"), "tab\there", "uni: \u00e9 \U0001F600")
a = b = []
a.append(1)
print(b, a is b, [] is [], None is None, 1 is not None)
t = 1,
u = ()
print(t, u, type(t).__name__, len(u), (1, 2) + t)
print(isinstance("s", str), isinstance(1.0, (int, float)), callable(print), callable(5), hasattr("s", "upper"), getattr([], "pop") is not None)
v = 5
v **= 2
v <<= 1
v |= 1
v ^= 3
v &= 0xff
v >>= 1
print(v)
def gen_items():
    yield "x", 1
    yield "y", 2
print(dict(gen_items()), list(map(lambda p: p[0] * p[1], gen_items())))
print(any([]), all([0]), list(filter(lambda n: n % 2, range(7))), list(reversed("abc")))
print(ord("€"), chr(8364), len("€"), "€".join(["a", "b"]), "a€b".split("€"), "€uro".startswith("€"), "x€".find("€"))
words = "the quick brown fox jumps over the lazy dog".split()
freq = {}
for w in words:
    freq[w] = freq.get(w, 0) + 1
print(sorted(freq.items(), key=lambda kv: (-kv[1], kv[0]))[:3], len(words), " ".join(w.capitalize() for w in words))
print([n for n in range(2, 30) if all(n % d for d in range(2, n))])
