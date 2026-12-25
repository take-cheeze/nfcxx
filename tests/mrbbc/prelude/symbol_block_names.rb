# &:name blocks of core methods: chomp and chop, and the ones the prelude gives
p ["a\n", "b"].map(&:chomp).map(&:swapcase), [["a", 0]].map(&:first)
p [+"x\n"].each(&:chomp!), [" a "].map(&:lstrip), ["ab"].map(&:succ), [[1, 2]].map(&:last), ["abc"].map(&:chop)
p [3].map(&:digits)
p [{ a: 1 }].map(&:invert), [[1, [2]]].map(&:flatten), ["ab"].map(&:chars), ["ab"].map(&:unicode_normalize)
