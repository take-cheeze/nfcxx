# finalization order when exceptions keep frames alive, and when containers drop a generator
def g(name):
    try:
        yield 1
    finally:
        print("finally", name)
def holder():
    it = g("unwound")
    next(it)
    raise ValueError("x")
try:
    holder()
except ValueError:
    print("caught")
print("after except")
def holder2():
    it = g("kept by e")
    next(it)
    raise KeyError("k")
saved = None
try:
    holder2()
except KeyError as e:
    saved = e
print("still saved")
saved = None
print("after drop")
def loop_gens():
    for i in range(2):
        it = g("loop%d" % i)
        next(it)
    print("loop done")
loop_gens()
print("after loop_gens")
def gen_in_gen():
    inner = g("inner-local")
    next(inner)
    yield "outer"
    print("outer resumed")
og = gen_in_gen()
next(og)
og = None
print("after og")
x = [g("list")]
next(x[0])
x[0] = None
print("after list slot")
d = {"k": g("dict")}
next(d["k"])
del d["k"]
print("after dict del")
