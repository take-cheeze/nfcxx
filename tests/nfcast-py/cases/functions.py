def f(a, b=2, *args, c, d=4, **kw):
    return (a, b, args, c, d, sorted(kw.items()))
print(f(1, c=3))
print(f(1, 5, 6, 7, c=8, e=9, z=0))
print(f(*[1, 2, 3], **{"c": 4, "d": 5}))
args = (10,)
kw = {"c": 1}
print(f(*args, 20, *[30], **kw, x=1))
def counter():
    n = 0
    def inc(by=1):
        nonlocal n
        n += by
        return n
    return inc
c1 = counter()
c1(); c1(5)
print(c1(), counter()())
g = 100
def use_global():
    global g
    g += 1
    return g
print(use_global(), g)
adders = [lambda x, i=i: x + i for i in range(3)]
print([a(10) for a in adders])
late = [lambda: i for i in range(3)]
print([fn() for fn in late])
def outer():
    x = "outer"
    def middle():
        def inner():
            return x
        return inner()
    return middle()
print(outer())
def fact(n):
    return 1 if n <= 1 else n * fact(n - 1)
print(fact(20))
def fib(n):
    a, b = 0, 1
    for _ in range(n):
        a, b = b, a + b
    return a
print([fib(i) for i in range(15)])
def kwonly(*, a, b=2):
    return a * b
print(kwonly(a=3), kwonly(b=5, a=2))
for call in (lambda: f(), lambda: f(1, 2), lambda: kwonly(1), lambda: fact(1, 2), lambda: f(1, c=1, a=2), lambda: fact(n=1, m=2)):
    try:
        call()
    except TypeError as e:
        print("TypeError:", e)
def deco(fn):
    def wrapper(*a, **k):
        print("calling", fn.__name__)
        return fn(*a, **k)
    return wrapper
@deco
def hello(who):
    return "hi " + who
print(hello("there"))
print((lambda *a, **k: (a, k))(1, 2, x=3))
def defaults_shared(x, acc=[]):
    acc.append(x)
    return acc
defaults_shared(1)
print(defaults_shared(2))
def rec(n):
    return rec(n + 1)
try:
    rec(0)
except RecursionError as e:
    print("RecursionError", e)
print(f.__name__, hello.__name__, counter.__qualname__, c1.__qualname__)
def unbound():
    print(zz)
    zz = 1
try:
    unbound()
except UnboundLocalError as e:
    print("UnboundLocalError:", e)
