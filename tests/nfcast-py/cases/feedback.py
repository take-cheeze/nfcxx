# Feedback before speculation (docs/notes/ast.md): a binary op profiles operand classes before
# specializing, re-profiles when they change kind, and gives up on mixed kinds. Also the extended
# int/float forms (floordiv, mod, pow, shifts, bitwise, float division/comparison), bound-method
# calls, list/tuple subscripts and tuple iteration.
s = 0
for i in range(10):
    s = s + i
print("int loop", s)
s = 0.0
for i in range(10):
    s = s + i * 0.5
print("float loop", s)
print(-7 // 2, -7 % 2, 7 // -2, 7 % -2, 2 ** 10, 1 << 10, 1024 >> 3, 12 & 10, 12 | 10, 12 ^ 10)
print(True + True, True & False, True | False)
print(1.5 + 2, 1.5 * 2, 7.0 / 2, 1 < 1.5, 2.0 >= 2, 1.5 == 1.5)
try:
    1 // 0
except ZeroDivisionError as e:
    print("div0", type(e).__name__)
try:
    xs = [1, 2]
    print(xs[5])
except IndexError as e:
    print("oob", type(e).__name__)

class C:
    def get(self, i):
        return self.data[i]
    def __init__(self):
        self.data = [10, 20, 30]
c = C()
total = 0
for i in range(3):
    total += c.get(i)
print("bound", total)
xs = [1, 2, 3]
print(xs[0], xs[-1], xs[1])
t = ("a", "b")
print(t[1], t[-1])
for x in t:
    print("tuple", x)
mixed = []
for x in [1, "a", 2.5]:
    mixed.append(x + x)
print("mixed gave up, still right", mixed)
