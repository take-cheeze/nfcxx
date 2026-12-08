def counter(n):
    for i in range(n):
        yield i


def pairs(xs):
    yield from zip(xs, xs[1:])
    return "done"


def echo():
    got = []
    while True:
        try:
            v = yield len(got)
        except KeyError as e:
            got.append(("err", e.args[0]))
            continue
        if v is None:
            return got
        got.append(v)


def driver():
    r = yield from pairs([1, 2, 3])
    yield r


g = echo()
next(g)
g.send("a")
g.throw(KeyError("k"))
g.send("b")
try:
    g.send(None)
except StopIteration as stop:
    final = stop.value
result = (list(counter(5)), list(driver()), final, sum(x * x for x in range(10)), any(c > 3 for c in counter(10)))
