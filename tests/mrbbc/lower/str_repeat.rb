# String#* fills by a byte, or by doubling what is there: every count about the powers of two, and the empty cases.
r = (0..9).map { |n| "abc" * n }
r << "x" * 5 << "x" * 0 << "" * 7 << ("ab" * 1000).size << ("abcde" * 777)[-7, 7] << ("abcde" * 777).count("e")
r << "\0" * 3 << ("\xc3\xa9" * 3).bytes
r << (begin; "a" * -1; rescue ArgumentError => e; e.class; end)
r
