def scale(a, factor=2):
    return a * factor


def span(lo, hi=10, step=1, *, label="span", sep=", "):
    return label + ": " + sep.join([str(v) for v in range(lo, hi, step)])


def opts(a, b=None, *, c, d=[1, 2]):
    if b is None:
        b = 0
    return (a, b, c, d)


def add(a, b):
    return a + b


def typed(a: int, b: float = 2.5, /, c: str = "x", *, d: int = 4) -> str:
    return str(a) + str(b) + c + str(d)


def fact(n, acc=1):
    if n <= 1:
        return acc
    return fact(n - 1, acc=acc * n)


result = (
    scale(3),
    scale(3, 5),
    scale(factor=4, a=2),
    span(2),
    span(0, 7, 3),
    span(1, 4, label="L"),
    span(1, hi=5, sep="|"),
    opts(1, c=3),
    opts(1, 2, c=3, d="x"),
    opts(c=9, a=8),
    add(a=1, b=2),
    add(1, b=2),
    fact(10),
    typed(1),
    typed(1, 2, "y"),
    typed(1, c="z", d=0),
    scale.__name__ if False else "ok",
)
