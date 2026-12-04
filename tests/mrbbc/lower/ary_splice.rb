# Array#[]=(start, length, value): an element, an Array's elements, an insertion, a deletion, a negative start and padding; the .want is CRuby's (mruby words the too-small IndexError differently)
r = []
a = [1, 2, 3, 4]
x = (a[1, 2] = :b)
r << a.dup << x
a[0, 1] = [7, 8, 9]
r << a.dup
a[2, 0] = [0]
r << a.dup
a[1, 3] = []
r << a.dup
a[-1, 1] = 5
r << a.dup
a[6, 2] = 1
r << a.dup
r << (begin; a[-20, 1] = 0; rescue IndexError => e; e.message; end)
r << (begin; a[0, -1] = 0; rescue IndexError => e; e.message; end)
r
