m = "include?"
k = :bytesize
["abc".send(m, "b"), "abc".send(k), "abc".public_send(m, "x"), "abc".send(:casecmp, "ABC")]
