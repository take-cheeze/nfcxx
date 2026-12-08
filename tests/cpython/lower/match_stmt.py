class Point:
    __match_args__ = ("x", "y")

    def __init__(self, x, y):
        self.x = x
        self.y = y


def describe(v):
    match v:
        case 0 | 1:
            return "small"
        case [x, y, *rest]:
            return f"seq {x} {y} {len(rest)}"
        case {"k": k, **others}:
            return f"map {k} {sorted(others)}"
        case Point(x=0, y=yy):
            return f"on y {yy}"
        case Point(a, b) if a == b:
            return "diagonal"
        case str() as s:
            return "str " + s
        case _:
            return "other"


result = [describe(v) for v in [0, [1, 2, 3, 4], {"k": 1, "z": 2}, Point(0, 5), Point(2, 2), "hi", 3.5]]
