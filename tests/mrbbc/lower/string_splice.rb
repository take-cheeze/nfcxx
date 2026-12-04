s = 'abcdef'
same = s
returned = s.[]=(1, 2, 'XYZ')
a = String.new(s)
s[-3, 2] = ''
b = String.new(s)
s[s.size, 0] = '!'
c = String.new(s)
s[2, 99] = "\0\xff"
s[0, 0] = ''
aliasing = 'abcd'
aliasing[1, 2] = aliasing
empty = ''
empty[0, 5] = 'ok'
result = [returned, a, b, c, s.bytes, same.equal?(s), aliasing, empty]
result
