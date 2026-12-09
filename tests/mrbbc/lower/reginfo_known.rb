# KnownInts: a register a LOADI set right before is used as an immediate. Facts must not outlive a jump target (the
# conditional's join), a send (a block can set the local: SETUPVAR) or a write.
def join(c)
  k = c ? 1 : 1000
  x = 5
  [x < k, x + k, x == k, x - k, x * k]
end
def by_block
  k = 3
  [1, 2].each { |e| k = e * 100 }
  r = [k + 1, k == 3, k < 4]
  k = 7
  r << (k + 1) << (k == 7)
  r
end
def bits(x)
  [x & 6, x | 6, x ^ 6, x >> 1, x == 6, x != 6]
end
def floats(f)
  [f + 1, f - 1, f * 2, f < 2, f == 2]
end
[join(true), join(false), by_block, bits(5), bits(-7), bits(1 << 40), floats(2.0), floats(0.5), floats(nil.to_i)]
