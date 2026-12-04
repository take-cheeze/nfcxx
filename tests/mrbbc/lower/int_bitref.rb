# Integer#[] (a bit of the two's complement): bits of positive and negative values, past 64 bits, and below bit 0; the .want is CRuby's (the pinned mruby has no Integer#[])
r = []
x = 0b1011_0110
r << (0..8).map { |i| x[i] }
r << -6[0] << -6[1] << -6[2] << -6[63] << -6[64] << -6[200]
r << 5[64] << 5[-1] << 0[0]
r << 0x7fff_ffff_ffff_ffff[62] << 0x7fff_ffff_ffff_ffff[63]
r << (0..15).map { |i| 0xa5a5[i] }.join
r
