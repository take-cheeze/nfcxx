a = "a\0\xff".b
copy = String.new(a)
hash = a.hash
a.setbyte(0, 98)
result = [''.hash, 'abc'.hash, hash, copy.hash, a.hash, ['abc', copy].map(&:hash),
 'abc'.__send__(:hash)]

result
