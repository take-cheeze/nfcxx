class Animal:
    kind = "animal"
    count = 0
    def __init__(self, name):
        self.name = name
        Animal.count += 1
    def speak(self):
        return self.name + " makes a sound"
    def __repr__(self):
        return "Animal(%r)" % self.name
class Dog(Animal):
    kind = "dog"
    def __init__(self, name, tricks=None):
        super().__init__(name)
        self.tricks = tricks or []
    def speak(self):
        return super().speak() + " (woof)"
    def __str__(self):
        return "Dog " + self.name
a = Animal("cat")
d = Dog("rex", ["sit"])
print(a.speak(), d.speak(), a.kind, d.kind, Animal.count, d.tricks)
print(repr(a), str(d), [a], isinstance(d, Animal), isinstance(a, Dog), type(d).__name__, Dog.__name__)
print(hasattr(d, "tricks"), getattr(d, "missing", "default"), d.__class__ is Dog, issubclass(Dog, Animal))
setattr(d, "age", 3)
print(d.age, sorted(vars(d).keys()))
class Vec:
    def __init__(self, x, y):
        self.x, self.y = x, y
    def __add__(self, o):
        return Vec(self.x + o.x, self.y + o.y)
    def __mul__(self, k):
        return Vec(self.x * k, self.y * k)
    def __eq__(self, o):
        return isinstance(o, Vec) and (self.x, self.y) == (o.x, o.y)
    def __lt__(self, o):
        return (self.x, self.y) < (o.x, o.y)
    def __len__(self):
        return 2
    def __getitem__(self, i):
        return (self.x, self.y)[i]
    def __repr__(self):
        return f"Vec({self.x}, {self.y})"
    def __iter__(self):
        yield self.x
        yield self.y
    def __contains__(self, v):
        return v in (self.x, self.y)
    def __call__(self, k):
        return self.x * k
    def __bool__(self):
        return bool(self.x or self.y)
v = Vec(1, 2) + Vec(3, 4)
print(v, v * 2, v == Vec(4, 6), v != Vec(0, 0), len(v), v[1], list(v), 6 in v, v(10), bool(Vec(0, 0)), sorted([Vec(2, 0), Vec(1, 5)]))
x, y = v
print(x, y, max([Vec(1, 1), Vec(3, 0)]), [c for c in v])
class Counter:
    def __init__(self, n):
        self.n = n
        self.i = 0
    def __iter__(self):
        return self
    def __next__(self):
        if self.i >= self.n:
            raise StopIteration
        self.i += 1
        return self.i
print(list(Counter(3)), [c for c in Counter(2)], sum(Counter(4)))
class Prop:
    def __init__(self):
        self._v = 1
    @property
    def v(self):
        return self._v * 10
    @v.setter
    def v(self, val):
        self._v = val
    @staticmethod
    def stat(a):
        return a + 1
    @classmethod
    def make(cls):
        return cls()
p = Prop()
p.v = 5
print(p.v, Prop.stat(1), p.stat(2), type(Prop.make()).__name__)
class Base:
    def hello(self):
        return "base hello from " + self.who()
    def who(self):
        return "base"
class Mid(Base):
    def who(self):
        return "mid"
class Leaf(Mid):
    def hello(self):
        return "leaf+" + super().hello()
print(Leaf().hello(), Mid().hello())
class WithClassAttr:
    items = []
    def add(self, x):
        self.items.append(x)
w1, w2 = WithClassAttr(), WithClassAttr()
w1.add(1); w2.add(2)
print(WithClassAttr.items)
class Ctx:
    def __init__(self, name):
        self.name = name
    def __enter__(self):
        print("enter", self.name)
        return self
    def __exit__(self, et, ev, tb):
        print("exit", self.name, et.__name__ if et else None, ev)
        return self.name == "suppress"
with Ctx("a") as c:
    print("inside", c.name)
with Ctx("suppress"):
    raise ValueError("hidden")
try:
    with Ctx("outer"), Ctx("inner"):
        raise KeyError("k")
except KeyError as e:
    print("propagated", e)
def with_return():
    with Ctx("ret"):
        return "returned"
print(with_return())
for i in range(2):
    with Ctx("loop%d" % i):
        if i == 0:
            continue
        break
class Empty:
    pass
e = Empty()
e.attr = 1
print(e.attr, Empty.__name__)
try:
    Empty(1)
except TypeError as ex:
    print(ex)
try:
    e.nope
except AttributeError as ex:
    print(ex)
class Shape:
    sides = 0
    def describe(self):
        return f"{type(self).__name__} with {self.sides} sides"
class Square(Shape):
    sides = 4
print(Square().describe(), Shape().describe())
