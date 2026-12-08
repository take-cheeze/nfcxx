# The frames of compiled code as CPython's own: sys._getframe and frame objects, the module a namedtuple, Enum or
# TypeVar is made in, inspect's stack, logging's caller, and warnings' stacklevel.
import sys
import collections
import enum
import typing


def who():
    f = sys._getframe(1)
    return f.f_code.co_name, f.f_globals["__name__"] == __name__, sorted(f.f_locals)


def caller():
    x = 1
    y = 2
    return who()


P = collections.namedtuple("P", "a b")
Color = enum.Enum("Color", "RED GREEN")
T = typing.TypeVar("T")
mods = [P.__module__, Color.__module__, T.__module__, sys._getframemodulename(0)]
out = [caller(), [m == __name__ for m in mods], sys._getframe().f_code.co_name, sys._getframe().f_lineno]
result = out

import inspect
import logging
import warnings


def outer():
    return inner()


def inner():
    fr = inspect.currentframe()
    return [fr.f_code.co_name, fr.f_back.f_code.co_name, fr.f_back.f_back.f_code.co_name,
            [s.function for s in inspect.stack()[:3]]]


class Grab(logging.Handler):
    def emit(self, record):
        out.append((record.funcName, record.lineno))


def logs():
    log = logging.getLogger("t")
    log.addHandler(Grab())
    log.warning("w")


def warns():
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        warnings.warn("x", stacklevel=2)
    return w[0].lineno


out.append(outer())
logs()
out.append(warns())


def boom(a):
    b = a * 2
    raise ValueError(b)


try:
    boom(21)
except ValueError as e:
    tb = e.__traceback__
    while tb.tb_next:
        tb = tb.tb_next
    fr = tb.tb_frame   # boom has returned: its frame object keeps its locals and its caller
    out.append((fr.f_code.co_name, sorted(fr.f_locals.items()), tb.tb_lineno, fr.f_lineno, fr.f_back.f_code.co_name))


class Base:
    def hello(self):
        return "base"


class Derived(Base):
    def hello(self):
        s = super()   # the bare super() reads the frame's self and __class__
        return "derived+" + s.hello()


def scope(k):
    v = k + 1

    def inner():
        return k

    return sorted(locals()), eval("v * 10"), inner()


out.append(Derived().hello())
out.append(scope(4))
