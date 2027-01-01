# CALL_KW fast path: repeated calls with the same keyword names, out of order, and the
# error cases that must still go through the generic binder. UNPACK_EX over lists/tuples.
def greet(name, punct, count):
    return (name + punct) * count
for i in range(3):
    print(greet("hi", "!", 2))
    print(greet(punct="?", count=1, name="yo"))
    print(greet("a", count=2, punct="."))
try:
    greet("x", "!", 1, extra=1)
except TypeError as e:
    print("unknown", type(e).__name__)
try:
    greet("x", "!", 1, "!")
except TypeError as e:
    print("duplicate", type(e).__name__)
try:
    greet("x", punct="!")
except TypeError as e:
    print("missing", type(e).__name__)

a, *mid, z = [1, 2, 3, 4, 5]
print(a, mid, z)
p, *rest = ("only",)
print(p, rest)
try:
    first, *others = []
except ValueError as e:
    print("short", type(e).__name__)
