# >> of a negative Bignum floors (rounds toward minus infinity) as CRuby's does; the pinned mruby's bigint truncates
# toward zero when bits are shifted out (int_shift_floor.want is CRuby's run).
def sr(a, b) = a >> b
nbig = -(1 << 100)
r = [nbig >> 1000, (nbig - 1) >> 99, (nbig - 1) >> 1, nbig >> 101, (nbig - 1) >> 100, (nbig - 1) >> 101, sr(nbig - 1, 63),
 sr(nbig - 1, 64), nbig << -101, (nbig - 1) << -1000, sr(-(2**64) - 1, 64), sr(-(2**64) - 1, 1), sr(-(2**70) + 1, 69),
 sr(nbig, 4611686018427387904), (nbig - 1) >> 37 << 37 < nbig - 1]
r
