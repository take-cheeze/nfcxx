#!/usr/bin/env python3
# nfcast-py microbenchmarks, in Python (tests/nfcast-py/bench.sh): the same 12 bodies as bench.cpp, run
# under whatever interpreter is available (CPython, PyPy, ...) so the engine's ops/s can be compared
# against a real Python. Not run by run.sh or CI: wall-clock numbers are for comparing builds on one
# machine, not for pass/fail. The nfcast-py numbers come from bench.cpp; this file only reports the
# interpreter's own numbers in the same shape.
import sys
import time


def run(name, fn, ops):
    t0 = time.perf_counter()
    fn()
    secs = time.perf_counter() - t0
    print(f"{name:<18} {ops:>10d} ops  {secs:7.3f} s  {ops / secs:>10.0f} ops/s")


def int_loop():
    s = 0
    for i in range(2000000):
        s = s + i


def float_loop():
    s = 0.0
    for i in range(2000000):
        s = s + i * 0.5


def list_subscr():
    xs = list(range(1000))
    s = 0
    for i in range(2000000):
        s += xs[i % 1000]


def dict_subscr():
    d = {str(i): i for i in range(1000)}
    s = 0
    for i in range(1000000):
        s += d[str(i % 1000)]


class C:
    def get(self, i):
        return i + 1


def method_call():
    c = C()
    s = 0
    for i in range(200000):
        s += c.get(i)


def add3(a, b, c):
    return a + b + c


def kw_call():
    s = 0
    for i in range(200000):
        s += add3(a=i, b=1, c=2)


def kwargs_call():
    s = 0
    for i in range(200000):
        s += add3(1, **{"b": 2, "c": 3})


def str_method():
    s = "hello world"
    t = 0
    for i in range(200000):
        t += len(s.upper())


def f(x):
    return x * 2


def nested_call():
    s = 0
    for i in range(500000):
        s += f(i)


def tuple_iter():
    t = tuple(range(100))
    s = 0
    for _ in range(20000):
        for x in t:
            s += x


if __name__ == "__main__":
    print(f"# {sys.executable} {sys.version.split()[0]}")
    run("int-loop", int_loop, 2000000)
    run("float-loop", float_loop, 2000000)
    # global-load is module-level in both harnesses (a LOAD_GLOBAL, not a local), so time it inline.
    x = 1
    t0 = time.perf_counter()
    s = 0
    for i in range(2000000):
        s += x
    secs = time.perf_counter() - t0
    print(f"{'global-load':<18} {2000000:>10d} ops  {secs:7.3f} s  {2000000 / secs:>10.0f} ops/s")
    run("list-subscr", list_subscr, 2000000)
    run("dict-subscr", dict_subscr, 1000000)
    run("method-call", method_call, 200000)
    run("kw-call", kw_call, 200000)
    run("kwargs-call", kwargs_call, 200000)
    run("str-method", str_method, 200000)
    run("nested-call", nested_call, 500000)
    run("tuple-iter", tuple_iter, 2000000)
