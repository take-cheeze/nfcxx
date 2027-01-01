# Generic LOAD_ATTR cache: str/list/dict/set methods resolved through the type dict, cached and
# bound per use. Special cases (native __name__) and missing attributes must stay generic.
s = "hello world"
for i in range(3):
    print(s.upper(), s.split(), s.startswith("he"), len(s))
xs = [3, 1, 2]
for i in range(2):
    xs.append(i)
    print(xs, xs.count(1), xs.index(2))
d = {"a": 1, "b": 2}
for i in range(2):
    print(d.get("a"), d.keys(), len(d))
print(len.__name__, print.__name__)
try:
    print(s.nosuchmethod)
except AttributeError as e:
    print("missing", type(e).__name__)
try:
    str.upper = 1
except TypeError as e:
    print("immutable", type(e).__name__)
