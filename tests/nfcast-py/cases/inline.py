# Compile-time inlining of pure leaf functions (no calls, yields, cells or try blocks): the inlined
# body must give the same result as a call, including a loop callee, a redefined name (not inlined),
# a decorated function (not inlined), and a generator dropped by a callee (finalized as on return).
def add(x, y):
    return x + y
print(add(1, 2), add(10, 20))
def total(xs):
    s = 0
    for x in xs:
        s += x
    return s
print(total([1, 2, 3, 4]), total([]))
def pick(x):
    return "v1"
print(pick(1))
pick = lambda x: "v2"
print(pick(1))
def deco(fn):
    def wrapper(*a, **k):
        print("decorated")
        return fn(*a, **k)
    return wrapper
@deco
def hello(who):
    return "hi " + who
print(hello("there"))
def first(gen):
    for v in gen:
        return v
def gen(name):
    try:
        yield 1
        yield 2
    finally:
        print("finally", name)
print(first(gen("first")))
print("after first")
def with_default(x, y=5):
    return x + y
print(with_default(1), with_default(1, 2))
def outer():
    def inner():
        return 42
    return inner()
print(outer())
