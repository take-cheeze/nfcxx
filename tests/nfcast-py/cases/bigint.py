# Bigints: int64 overflow widens to arbitrary precision (never a wrong number, never OverflowError),
# and results that fit again shrink back to tagged ints.
big = 2 ** 63
print(big, big + 1, big - 1, big * 2, big // 3, big % 3)
print(2 ** 100, 2 ** 100 + 2 ** 100, -(2 ** 65))
print(-big // 3, -big % 3, big // -3, big % -3)  # Python floor semantics
print(1 << 100, 2 ** 64 >> 4, (2 ** 64) & (2 ** 63), (2 ** 64) | 1, (2 ** 64) ^ (2 ** 63))
print(-(2 ** 63), abs(-(2 ** 64)), -(-9223372036854775808))
print(big > 2 ** 62, big < 2 ** 64, big == 2 ** 63, big != 2 ** 62, big <= 2 ** 63, big >= 2 ** 63)
print(2 ** 70 > 9223372036854775807, -(2 ** 70) < -9223372036854775808)
print(bool(2 ** 100), bool(0), (2 ** 63) / 2 ** 63)
d = {2 ** 63: "big"}
print(d[2 ** 63], d.get(2 ** 64), hash(2 ** 63) == hash(2 ** 63))
print(int(2 ** 64), str(2 ** 65), type(2 ** 63).__name__)
print((2 ** 64) ** 2, (2 ** 64) ** -1)
print(2 ** 63 - 2 ** 63, (2 ** 64) >> 64, (-(2 ** 64)) >> 64)
