# Hot code for tools/nfcast-py-lower: suspension-free functions over ints/floats/lists.
# lower_test.cpp lowers these and checks the generated C++ against the interpreter.
def sum_range(n):
    s = 0
    for i in range(n):
        s += i * 2
    return s

def total(xs):
    s = 0.0
    for x in xs:
        s += x
    return s

def pick(a, b):
    if a > b:
        return a
    return b

def pair(a, b):
    return [a, b, a + b]

def not_hot(x):
    return x + len("abc")
