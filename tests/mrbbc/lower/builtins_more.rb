# Integer#chr, Array#min/flatten/compact/take/delete_at/replace/count, String#chars/bytes/count/to_i(base)/replace, +@
# (chars of non-ASCII UTF-8 is by character, as in CRuby; the pinned mruby has no UTF-8 strings and splits bytes.)
r = []
r << 65.chr << 0.chr.bytesize << 255.chr.bytes
r << [3, 1, 2].min << [].min << ["b", "a", "c"].min << [:y, :x].min << [2.5, 1.5].min
r << [1, [2, [3, [4]]], [], 5].flatten << [nil, 1, nil, [nil]].compact
r << [1, 2, 3].take(2) << [1].take(5) << [].take(0)
a = [10, 20, 30, 40]
r << a.delete_at(1) << a.delete_at(-1) << a.delete_at(9) << a
b = [1, 2]
r << b.replace([7, 8, 9]) << b << b.equal?(b.replace(b))
s = +"abc"
r << s.replace("xyz") << s
r << "hello".chars << "ab".bytes << "".chars
r << "hello world".count("lo") << "hello".count("a-y") << "hello".count("^l") << "abc".count("")
r << "ff".to_i(16) << "0x1f".to_i(16) << "-101".to_i(2) << "z".to_i(36) << "12_34".to_i(10) << "9".to_i(8) << " 0b11".to_i(2)
r << "ffffffffffffffffffff".to_i(16)
r << [1, 2, 1, 3, 1].count(1) << [1, 2].count << { a: 1 }.count
r << +5 << +2.5
r
