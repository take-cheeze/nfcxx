class MyError(Exception):
    pass
class Sub(MyError):
    def __init__(self, code):
        super().__init__("code %d" % code)
        self.code = code
def risky(n):
    if n == 0:
        raise MyError("zero")
    if n == 1:
        raise Sub(7)
    if n == 2:
        return [][1]
    if n == 3:
        return {}["k"]
    if n == 4:
        return undefined_name
    if n == 5:
        return None.attr
    if n == 6:
        return 1 + "a"
    if n == 7:
        raise ValueError
    return "ok"
for n in range(9):
    try:
        print(n, risky(n))
    except Sub as e:
        print(n, "Sub", e, e.code, e.args, isinstance(e, MyError))
    except MyError as e:
        print(n, "MyError", e, repr(e))
    except (IndexError, KeyError) as e:
        print(n, type(e).__name__, e)
    except Exception as e:
        print(n, type(e).__name__, str(e), e.args)
    else:
        print(n, "no error")
    finally:
        print(n, "finally")
def order():
    try:
        try:
            raise ValueError("inner")
        finally:
            print("inner finally")
    except ValueError as e:
        print("outer caught", e)
        try:
            raise TypeError("during handling")
        except TypeError as e2:
            print("context:", repr(e2.__context__))
    return "done"
print(order())
def ret_in_finally():
    try:
        return "try"
    finally:
        print("finally runs before return")
print(ret_in_finally())
def override():
    try:
        return 1
    finally:
        return 2
print(override())
def swallow():
    for i in range(3):
        try:
            if i == 1:
                raise KeyError(i)
        except KeyError:
            continue
        finally:
            print("loop finally", i)
        print("body", i)
swallow()
def brk():
    while True:
        try:
            break
        finally:
            print("break finally")
    return "after break"
print(brk())
try:
    try:
        raise ValueError("a")
    except ValueError:
        raise
except ValueError as e:
    print("re-raised", e)
try:
    raise RuntimeError("wrapped") from KeyError("cause")
except RuntimeError as e:
    print(e, repr(e.__cause__), e.__suppress_context__ if hasattr(e, "__suppress_context__") else True)
try:
    raise TypeError("t") from None
except TypeError as e:
    print("from None:", e.__cause__)
e_saved = None
try:
    raise ValueError("saved")
except ValueError as e:
    e_saved = e
print(e_saved, e_saved.args)
try:
    e
except NameError:
    print("e is cleared after except")
def nested_finally():
    out = []
    try:
        try:
            out.append(1)
            return out
        finally:
            out.append(2)
    finally:
        out.append(3)
print(nested_finally())
try:
    raise Exception("a", 1)
except Exception as e:
    print(e, e.args, str(e))
try:
    raise KeyError("k")
except LookupError as e:
    print("LookupError catches KeyError", e)
print(issubclass(ZeroDivisionError, ArithmeticError), issubclass(StopIteration, Exception), issubclass(GeneratorExit, Exception))
try:
    raise 42
except TypeError as e:
    print(e)
def cleanup_order():
    try:
        try:
            raise ValueError("x")
        except ValueError:
            print("handler")
            raise KeyError("y")
        finally:
            print("finally after handler raised")
    except KeyError as e:
        print("got", repr(e), "context", repr(e.__context__))
cleanup_order()
try:
    int("nope")
except ValueError as e:
    print(e)
try:
    x = [1, 2][5]
except IndexError as e:
    print(e)
try:
    a, b = [1, 2, 3]
except ValueError as e:
    print(e)
try:
    print(len(5))
except TypeError as e:
    print(e)
