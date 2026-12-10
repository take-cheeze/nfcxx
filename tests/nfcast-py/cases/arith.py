# int and float arithmetic with Python's signs and rounding
for a in (7, -7, 0, 13):
    for b in (3, -3, 5):
        print(a, b, a + b, a - b, a * b, a // b, a % b, a / b, divmod(a, b))
print(2 ** 10, 2 ** -1, (-2) ** 3, 2.0 ** 0.5, 10 ** 18)
print(7.5 // 2, -7.5 // 2, 7.5 % 2, -7.5 % 2, 7.5 % -2)
print(1 << 10, -16 >> 2, 5 & 3, 5 | 3, 5 ^ 3, ~5, -(-3))
print(True + True, True * 3, True & False, True | False, 3 / 2, 4 / 2)
print(0.1 + 0.2, 1e16, 1.5e-5, 123456789.123, 1e22, -0.0, 100.0, 2.5e-7)
print(round(2.5), round(3.5), round(-2.5), round(1.2345, 2), round(1234, -2), round(1250, -2), round(2.675, 2))
print(abs(-3), abs(-3.5), int(3.9), int(-3.9), int("42"), int("-17"), int("ff", 16), int("0x1f", 0), float("3.25"), float("inf"))
print(max(3, 7, 1), min([4, 2, 8]), sum([1, 2, 3]), sum([0.5, 0.25]), max("abc"), min((3, 1), (2, 9)))
print(pow(2, 10), pow(3, 4, 5), hex(255), oct(8), bin(5), hex(-255))
print(1 == 1.0, 1 < 2.5, 2 ** 62, -2 ** 62, 9007199254740993 * 1)
x = 10
x += 5; x -= 3; x *= 2; x //= 5; x **= 2; x %= 7
print(x)
y = 1.5
y += 1; y /= 2
print(y)
print(float(7), 7.0 == 7, hash(1) == hash(1.0), 3 // 1.0, 0.0 == -0.0)
print(chr(65), ord("A"), chr(0x3042), ord("あ"))
print(1 < 2 < 3, 1 < 3 < 2, 3 > 2 >= 2 > 1, 1 == 1 != 2)
for e in ("1/0", "1//0", "1%0", "1.0/0", "0**-1", "1<<-1", "2**63", "int('x')", "float('y')"):
    try:
        r = {"1/0": lambda: 1 / 0, "1//0": lambda: 1 // 0, "1%0": lambda: 1 % 0, "1.0/0": lambda: 1.0 / 0, "0**-1": lambda: 0 ** -1,
             "1<<-1": lambda: 1 << -1, "2**63": lambda: 2 ** 62, "int('x')": lambda: int('x'), "float('y')": lambda: float('y')}[e]()
        print(e, "=", r)
    except (ZeroDivisionError, ValueError) as ex:
        print(e, type(ex).__name__, ex)
print(pow(3, 4, 5), pow(2, 100, 1000000007), pow(-3, 3, 7), pow(3, 3, -7), pow(123456789, 987654321, 2305843009213693951))
