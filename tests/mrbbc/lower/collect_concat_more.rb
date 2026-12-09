a = [1]
a.concat([2, 3], [4])
a.concat()
xs = [[5], [6, 7]]
a.concat(*xs)
b = [10, 20]
b.concat(b, [30])
s = +"hi"
s.concat(" ", "there")
s.concat(s, "!")
c = [1, 2, 3].collect { |x| x * 2 }
d = { x: 1, y: 2 }.collect { |k, v| [k, v + 10] }
unchanged = [1]
error = begin
  unchanged.concat([2], 3)
  false
rescue TypeError
  true
end
[a, b, s, c, d, unchanged, error]
