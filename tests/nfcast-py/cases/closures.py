def make_counter():
    count = 0
    def incr():
        nonlocal count
        count += 1
        return count
    def get():
        return count
    return incr, get
inc, get = make_counter()
inc(); inc()
print(get())
def make_adders():
    return [lambda x, k=k: x + k for k in range(3)]
print([f(1) for f in make_adders()])
def outer():
    v = 1
    def change():
        nonlocal v
        v = 2
    change()
    return v
print(outer())
def cell_param(x):
    def get():
        return x
    x = x * 2
    return get
print(cell_param(5)())
def deep():
    a = 1
    def l1():
        b = 2
        def l2():
            return a + b
        return l2
    return l1()()
print(deep())
def gen_closure():
    total = 0
    def add(v):
        nonlocal total
        total += v
    for i in range(4):
        add(i)
        yield total
print(list(gen_closure()))
def memo(fn):
    cache = {}
    def wrapped(n):
        if n not in cache:
            cache[n] = fn(n)
        return cache[n]
    return wrapped
@memo
def slow_fib(n):
    return n if n < 2 else slow_fib(n - 1) + slow_fib(n - 2)
print(slow_fib(80))
x = "global"
def shadow():
    x = "local"
    def inner():
        return x
    return inner()
print(shadow(), x)
def class_in_func():
    secret = 42
    class K:
        def reveal(self):
            return secret
    return K().reveal()
print(class_in_func())
