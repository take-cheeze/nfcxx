class Oops(Exception):
    pass


def f():
    raise Oops("boom")


f()
