# String#[] with an index, and with a start and a length, on ASCII text
s = 'abcdef'
r = []
r << s[0] << s[-1] << s[6] << s[2, 3] << s[-3, 2] << s[6, 2] << s[7, 1] << s[2, 0] << s[1, -1] << s[-9, 2]
r << ''[0] << s[0, 100]
r
