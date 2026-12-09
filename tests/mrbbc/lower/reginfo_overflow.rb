# Tagged-word + and - (emit_word_op): the result is stored only when the wrapping operation does not overflow; anything
# else is the runtime's boxed integer or Bignum. The values cross the small range of each layout (2^30 for 4, 2^62 for 8).
def edges(base)
  out = []
  a = base - 2
  4.times do
    out << a + 1 << a - 1 << a + a << a - (-a) << -a - a << a + (-1) << a - 1 << 1 + a
    b = -a
    out << b - 1 << b + (-1) << b - a << b + b
    a += 1
  end
  out
end
def loop_up(start, n)
  i = start
  while i < start + n
    i += 1
  end
  i
end
def mixed(x)
  [x + 3, x - 3, 3 - x, x * 3, x * -2, x.abs < 4 ? x + 2.5 : 0, x.abs < 4 ? x - 0.5 : 0]
end
r = []
r << edges(1 << 30) << edges(1 << 62) << edges(1 << 63)
r << loop_up((1 << 30) - 3, 6) << loop_up((1 << 62) - 3, 6) << loop_up(-(1 << 62) - 3, 6)
r << mixed(0) << mixed(-1) << mixed((1 << 30) - 1) << mixed(-(1 << 30)) << mixed((1 << 62) - 1) << mixed(-(1 << 62))
r
