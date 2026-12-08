def value():
    return 1


def twice(fn, x):
    return fn(fn(x))


ops = [value, len, lambda v: v * 2]
result = (value.__name__, value.__qualname__, twice(lambda v: v + 3, 1), [op.__name__ for op in ops], ops[2](21))
