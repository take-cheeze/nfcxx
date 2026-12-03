# Integer ** past 64 bits is a Bignum (squaring with the Bignum multiplication)
r = []
r << (2 ** 64).to_s
r << (3 ** 50).to_s
r << (10 ** 25 - 1).to_s(16)
r << ((-7) ** 23).to_s
r << (2 ** 62 + 2 ** 62).to_s
r
