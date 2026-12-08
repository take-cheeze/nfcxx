# except*: splitting exception groups, naked exceptions, the rest reraised, and nesting.
out = []


def f(eg):
    try:
        raise eg
    except* ValueError as e:
        out.append(("value", [repr(x) for x in e.exceptions]))
    except* (TypeError, KeyError) as e:
        out.append(("type/key", sorted(repr(x) for x in e.exceptions)))


f(ExceptionGroup("g", [ValueError(1), TypeError(2), KeyError(3)]))
f(ExceptionGroup("g", [ValueError(4)]))
try:
    raise ValueError(5)
except* ValueError as e:
    out.append((type(e).__name__, repr(e.exceptions)))
try:
    f(ExceptionGroup("g", [ValueError(6), OSError(7)]))
except ExceptionGroup as rest:
    out.append(("rest", repr(rest.exceptions)))
try:
    try:
        raise ExceptionGroup("g", [ValueError(8)])
    except* ValueError:
        raise KeyError(9)
except KeyError as e:
    out.append(("raised in handler", repr(e), type(e.__context__).__name__))
result = out
