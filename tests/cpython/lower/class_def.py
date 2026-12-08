class Box:
    size = 3

    def __init__(self, items):
        self.items = list(items)

    def __len__(self):
        return len(self.items)

    def __repr__(self):
        return f"Box({self.items!r})"

    @property
    def first(self):
        return self.items[0]

    @classmethod
    def of(cls, *xs):
        return cls(xs)

    @staticmethod
    def kind():
        return "box"


class Sized(Box):
    def __init__(self, items, limit=2):
        super().__init__(items[:limit])
        self.limit = limit

    def __repr__(self):
        return "Sized:" + super().__repr__()


class Meta(type):
    def __new__(mcls, name, bases, ns, **kw):
        ns["tag"] = kw.get("tag", "none")
        return super().__new__(mcls, name, bases, ns)


class Tagged(metaclass=Meta, tag="t1"):
    pass


b = Box.of(1, 2, 3)
s = Sized([5, 6, 7])
result = (Box.size, len(b), b, b.first, Box.kind(), s, len(s), isinstance(s, Box), Tagged.tag, type(Tagged).__name__)
