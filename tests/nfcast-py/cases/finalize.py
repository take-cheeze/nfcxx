# generators dropped while paused run their finally blocks where CPython runs them (reference counting)
def g(name):
    try:
        yield 1
        yield 2
    finally:
        print("finally", name)
for x in g("break"):
    print("got", x)
    break
print("after break")
it = g("rebind")
next(it)
it = None
print("after rebind")
def use_local():
    local = g("local")
    next(local)
    print("returning")
    return 0
use_local()
print("after return")
h = g("del")
next(h)
del h
print("after del")
next(g("temporary"))
print("after temporary")
def first(gen):
    for v in gen:
        return v
print(first(g("first")))
print("after first")
def nested():
    try:
        yield from g("inner")
    finally:
        print("finally outer")
n = nested()
next(n)
n = None
print("after nested")
keep = g("kept")
next(keep)
print("kept is still paused")
keep.close()
print("after explicit close")
def never_started():
    try:
        yield 1
    finally:
        print("never printed")
ns = never_started()
ns = None
print("after never started")
class Holder:
    pass
hd = Holder()
hd.gen = g("attr")
next(hd.gen)
hd.gen = None
print("after attr reset")
