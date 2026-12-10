def count(n):
    i = 0
    while i < n:
        yield i
        i += 1
print(list(count(4)), [x * 2 for x in count(3)], sum(count(101)))
g = count(2)
print(next(g), next(g), next(g, "done"))
try:
    next(g)
except StopIteration:
    print("StopIteration")
def echo():
    received = []
    while True:
        x = yield len(received)
        if x is None:
            return received
        received.append(x)
e = echo()
print(next(e), e.send("a"), e.send("b"))
try:
    e.send(None)
except StopIteration as s:
    print("returned", s.value)
def inner():
    yield 1
    r = yield 2
    return "inner-ret:" + str(r)
def outer():
    v = yield from inner()
    print("outer got", v)
    yield from [10, 20]
    yield from range(2)
    return "outer-ret"
o = outer()
print(next(o), next(o), o.send("S"), next(o), next(o), next(o))
try:
    next(o)
except StopIteration as s:
    print("outer stopped", s.value)
def thrower():
    try:
        yield 1
        yield 2
    except ValueError as ex:
        print("gen caught", ex)
        yield "recovered"
    finally:
        print("thrower finally")
t = thrower()
print(next(t), t.throw(ValueError("boom")))
t.close()
print("closed")
def ignore_exit():
    try:
        yield 1
    except GeneratorExit:
        yield 2
ie = ignore_exit()
next(ie)
try:
    ie.close()
except RuntimeError as ex:
    print("RuntimeError", ex)
def catch_exit():
    try:
        yield 1
    except GeneratorExit:
        print("got GeneratorExit")
        raise
ce = catch_exit()
next(ce)
ce.close()
ce.close()
print("close twice ok")
def bad():
    yield 1
    raise StopIteration("x")
try:
    list(bad())
except RuntimeError as ex:
    print("RuntimeError", ex)
gen_expr = (i * i for i in range(5) if i % 2)
print(type(gen_expr).__name__, list(gen_expr), list(gen_expr))
def delegator():
    try:
        yield from thrower()
    finally:
        print("delegator finally")
dg = delegator()
print(next(dg), dg.throw(ValueError("via delegation")))
dg.close()
def fib():
    a, b = 0, 1
    while True:
        yield a
        a, b = b, a + b
out = []
for v in fib():
    if v > 50:
        break
    out.append(v)
print(out)
it = iter([1, 2, 3])
print(next(it), list(it), next(it, "end"))
def gen_with_return():
    yield 1
    return 5
print(list(gen_with_return()))
def running():
    yield g2.gi_running
g2 = running()
print(next(g2))
def self_next():
    yield next(g3)
g3 = self_next()
try:
    next(g3)
except ValueError as ex:
    print("ValueError", ex)
z = zip(count(3), "abc")
print(list(z), list(enumerate(count(2))), dict(zip(count(2), count(2))), list(map(str, count(3))), sorted(count(3), reverse=True))
print(max(count(4)), min(count(4), key=lambda x: -x), any(x > 1 for x in count(3)), all(x < 1 for x in count(3)), ",".join(str(x) for x in count(3)))
a, b, c = count(3)
print(a, b, c, [*count(2), *"xy"], tuple(count(2)), set(count(2)) == {0, 1})
