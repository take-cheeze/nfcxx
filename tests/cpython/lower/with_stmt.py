log = []


class Res:
    def __init__(self, name, swallow=False):
        self.name = name
        self.swallow = swallow

    def __enter__(self):
        log.append("enter " + self.name)
        return self

    def __exit__(self, typ, val, tb):
        log.append("exit " + self.name + " " + (typ.__name__ if typ else "-"))
        return self.swallow


with Res("a") as r, Res("b"):
    log.append("body " + r.name)
with Res("c", swallow=True):
    raise ValueError("x")
try:
    with Res("d"):
        {}["missing"]
except KeyError as e:
    log.append("caught " + repr(e))
finally:
    log.append("finally")
result = log
