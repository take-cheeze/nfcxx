# String#bytesplice(start, length, replacement): in bytes, from the end when start is negative, shorter and longer replacements,
# and its errors
def err
  yield
rescue => e
  [e.class.to_s, e.message]
end
a = "hello world" + ""
r = [a.bytesplice(0, 5, "HE").dup, a.equal?(a.bytesplice(0, 0, "")), a.bytesplice(-5, 5, "there, all").dup, a.size]
r << a.bytesplice(3, 0, "|").dup << a.bytesplice(a.bytesize, 9, "$").dup << a.bytesplice(2, 100, "").dup
b = "h\u00e9llo" + ""
r << b.bytesplice(1, 2, "e").bytes << err { ("h\u00e9" + "").bytesplice(2, 1, "x") } << err { ("h\u00e9" + "").bytesplice(0, 2, "x") }
r << err { a.bytesplice(20, 1, "x") } << err { a.bytesplice(-20, 1, "x") } << err { a.bytesplice(0, -1, "x") }
r << err { "frozen".freeze.bytesplice(0, 1, "x") } << err { a.bytesplice(0, 1, 5) }
c = ("abcdef" + "").b
d = c
r << c.bytesplice(1, 2, "\xff\x00".b).bytes << d.equal?(c) << c.encoding.to_s
r
