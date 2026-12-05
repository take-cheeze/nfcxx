# Integer#<< and Integer#>> (mruby 4.0's int_lshift and int_rshift): a negative count shifts the other way, a result past
# 64 bits is a Bignum, >> floors, and a Float count is truncated.
def sh(a, b) = a << b
def sr(a, b) = a >> b
x = 1
big = x << 100
nbig = -big
least = -9223372036854775807 - 1
small = [1 << 3, x << 64, -1 << 70, 5 >> -2, -5 >> 1, -5 >> 100, 5 >> 100, 1 << -1, -7 >> 1, -8 >> 3, -9 >> 3, -1 >> 1]
edges = [sh(3, 62), sh(-3, 63), sh(-1, 63), sh(1, 62), sh(1, 63), sr(5, -70), sr(-5, -70), sr(-1, 62), sr(-1, 63), sr(least, 63),
         sr(least, 62), sh(least, 1), sh(least, -1), sr(9223372036854775807, 62), sh(4611686018427387903, 1),
         sh(-4611686018427387904, 1), sh(-4611686018427387904, 2), sr(-1, 9223372036854775807), sh(-1, -9223372036854775807),
         sh(0, 1000), sr(0, -1000), sh(0, 9223372036854775807), sh(7, 0), sr(big, 0)]
floats = [sh(1, 1.5), sr(7, 1.9), sh(1, 2.9), sh(1, -2.9), sh(0, 0.5), big >> 1.5, big << 2.5, sh(3, 64.7)]
bigs = [big >> 99, big << -98, big << 3, big >> 100, big >> 101, big >> 1000, big >> -3, big << 1, nbig << 5, nbig >> 99,
        nbig >> 100, nbig << -100, (big + 1) << 37, sh(big, 32) >> 32 == big, (nbig << 64) >> 64 == nbig, big >> 37 << 37,
        sr(big * big, 150), (x << 64) >> 1, (x << 64) >> 64, ((x << 64) - 1) >> 32, nbig >> 36, nbig >> 37 << 37]
mixed = [[1, 2, 3].inject(:<<), [256, 2].inject(:>>), [x << 70, 3].inject(:>>), (1..4).map { |i| i << (i * 20) }]
[small, edges, floats, bigs, mixed]
