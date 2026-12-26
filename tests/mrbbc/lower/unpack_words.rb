# unpack of every word left (V*, L<*, l<*, Q<*, q<*): signs, the bytes that are no whole word, a directive before and after.
s = [1, 0xffffffff, 0x80000000, 7].pack("V*")
q = [1, -1, -(2**40), 2**61].pack("q<*")
r = [s.unpack("V*"), s.unpack("l<*"), s.unpack("L<*"), (s + "abc").unpack("V*"), "".unpack("V*"), "abc".unpack("Q<*")]
r << q.unpack("q<*") << q[0, 8].unpack("Q<*") << (q + "xy").unpack("q<*a*") << s.unpack("CV*") << s.unpack("N*") << s.unpack("V2")
r << [2**62, -(2**62), 2**62 - 1].pack("q<*").unpack("q<*")
big = (0...3000).to_a
r << (big.pack("V*").unpack("V*") == big) << (big.pack("Q<*").unpack("Q<*") == big)
r
