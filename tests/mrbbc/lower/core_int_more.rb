# Integer and Float: gcd, lcm, remainder, pred, next_float, Integer.sqrt, divmod of Floats, to_i past 64 bits, and by name.
r = []
r << begin
  [12.gcd(18), -12.gcd(18), 0.gcd(5), 0.gcd(0), 12.lcm(18), -4.lcm(6), 0.lcm(3), 12.gcdlcm(-18), (2**70).gcd(2**65), (2**40).lcm(3**30)]
end
r << begin
  [7.remainder(-3), -7.remainder(3), -7.remainder(-3), 7.5.remainder(-2), -7.5.remainder(2), 6.remainder(3), 5.remainder(Float::INFINITY), -5.remainder(Float::INFINITY)]
end
r << begin
  [1.gcd(1.5)] rescue [$!.class, $!.message]
end
r << begin
  [5.pred, -5.pred, (2**62).pred, 1.0.next_float, 1.0.prev_float, 0.0.next_float]
end
r << begin
  [Integer.sqrt(0), Integer.sqrt(1), Integer.sqrt(24), Integer.sqrt(25), Integer.sqrt(10**30), Integer.sqrt(24.9), Math.sqrt(4)]
end
r << begin
  Integer.sqrt(-1) rescue [$!.class, $!.message]
end
r << begin
  [1.5.divmod(0.4), -1.5.divmod(0.4), 7.divmod(2.0), -7.divmod(2), 7.5.divmod(-2), 1e20.divmod(3), 7.divmod(-2)]
end
r << begin
  1.5.divmod(0) rescue [$!.class, $!.message]
end
r << begin
  [1e20.to_i, -1e25.to_i, 1.5e300.to_i.to_s.size, 9223372036854775808.0.to_i, 2.0**70 == (2.0**70).to_i]
end
r << begin
  [6, 4].inject(:gcd)
end
r << begin
  5.send(:pred)
end
r << begin
  [3.method(:gcd).call(6), [[1, 2]].public_send(:assoc, 1), {a: 1}.send(:store, :b, 2)]
end
r
