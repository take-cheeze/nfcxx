# Array#slice! and String#slice! of an index or a Range: the removed part, and the receiver without it
r = []
a = [1, 2, 3, 4, 5]
r << a.slice!(1..2) << a.dup << a.slice!(3..-1) << a.dup << a.slice!(5..-1) << a.slice!(-1) << a.dup << a.slice!(10)
b = [0, 1, 2, 3]
r << b.slice!(1...3) << b << b.slice!(0..) << b << b.slice!(0..-1)
s = +"hello world"
r << s.slice!(5..-1) << s << s.slice!(0...2) << s << s.slice!(9..)
r
