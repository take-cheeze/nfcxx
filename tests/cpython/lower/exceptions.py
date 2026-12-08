class AppError(Exception):
    def __init__(self, code):
        super().__init__(f"code {code}")
        self.code = code


def risky(n):
    if n == 0:
        raise AppError(7)
    if n == 1:
        raise ValueError("bad") from KeyError("k")
    return n


out = []
for n in range(3):
    try:
        out.append(risky(n))
    except AppError as e:
        out.append((e.code, str(e)))
    except ValueError as e:
        out.append((str(e), type(e.__cause__).__name__))
    else:
        out.append("else")
    finally:
        out.append("fin")
try:
    try:
        raise TypeError("inner")
    except TypeError:
        raise RuntimeError("outer")
except RuntimeError as e:
    out.append(type(e.__context__).__name__)
result = out
