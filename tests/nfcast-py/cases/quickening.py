# Quickened inline caches (LOAD_GLOBAL / LOAD_ATTR / CALL / FOR_ITER): a cache must give the same result as the
# generic form when the thing it assumed changes underneath it -- a global rebound, a class attribute replaced,
# an instance attribute shadowing a class one, a different function in the same call site, a list growing
# during iteration -- and a generator dropped after being loaded through a cached LOAD_GLOBAL must still
# run its finally block (a cache is not a root).
def pick(x):
    return "v1"
for i in range(3):
    print(pick(1))
pick = lambda x: "v2"
for i in range(2):
    print(pick(1))

class C:
    kind = "class"
    def who(self):
        return "method"
c = C()
for i in range(2):
    print(c.kind, c.who())
C.kind = "changed"
for i in range(2):
    print(c.kind, c.who())
c.kind = "instance"
for i in range(2):
    print(c.kind)
del c.kind
print(c.kind)

def f(n):
    return n + 1
def g(n):
    return n * 10
fn = f
for i in range(3):
    print(fn(5))
fn = g
for i in range(3):
    print(fn(5))

xs = [1, 2, 3]
for x in xs:
    print(x)
    if x == 1:
        xs.append(4)
for x in range(3):
    print(x)

def gen():
    try:
        yield 1
    finally:
        print("gen finally")
it = gen()
print(next(it))
it = None
print("after drop")
