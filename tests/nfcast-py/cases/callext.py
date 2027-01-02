# CALL_EX fast path: *args / **kwargs calls to an eligible function, repeated, plus the
# error cases that must still go through the generic binder.
def add3(a, b, c):
    return a + b + c
args = (1, 2, 3)
for i in range(3):
    print(add3(*args))
    print(add3(1, *(2, 3)))
    print(add3(a=1, b=2, c=3))
    print(add3(1, **{"b": 2, "c": 3}))
try:
    add3(1, 2, **{1: 3})
except TypeError as e:
    print("nonstring", type(e).__name__)
try:
    add3(1, 2, **{"z": 3})
except TypeError as e:
    print("unknown", type(e).__name__)
try:
    add3(1, 2, 3, **{"c": 9})
except TypeError as e:
    print("duplicate", type(e).__name__)
