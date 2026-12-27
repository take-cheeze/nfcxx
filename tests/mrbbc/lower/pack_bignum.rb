# Array#pack of an Integer past 64 bits: the low bits of its two's complement, in each size and order
vals = [(1 << 63), (1 << 64) - 1, 1 << 64, (1 << 70) + 0x0102030405060708, -(1 << 63) - 1, -(1 << 65) - 3, -(1 << 64), 3**50, -(3**90)]
r = vals.map { |v| ["C", "v", "n", "V", "N", "Q<", "Q>", "q<"].map { |f| [v].pack(f).unpack("C*") } }
r << (vals.pack("Q<*").unpack("Q<*") == vals.map { |v| v & (1 << 64) - 1 })
r
