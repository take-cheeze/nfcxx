# String concatenation specializes (Q_STR); STORE_ATTR fast path for plain
# instances, with a property and a subclass staying on the generic path.
s = ""
for i in range(5):
    s = s + "ab"
print(s)
print("x" * 3, "%d" % 7)
try:
    "a" + 1
except TypeError as e:
    print("str+int", type(e).__name__)

class P:
    def __init__(self):
        self._v = 0
    @property
    def v(self):
        return self._v
    @v.setter
    def v(self, x):
        self._v = x * 2
p = P()
for i in range(3):
    p.v = i
print("property", p.v)

class Plain:
    pass
o = Plain()
for i in range(5):
    o.x = i
    o.y = i * 10
print("plain", o.x, o.y)

class Sub(Plain):
    pass
s2 = Sub()
s2.x = 42
print("sub", s2.x)
