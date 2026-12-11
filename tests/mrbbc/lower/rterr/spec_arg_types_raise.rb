# Methods specialized by argument types: an error raised in an entry of (small Integer, small Integer)
def half(a, b) = a / b + a * b
s = 0
i = 3
while i >= 0
  s += half(12, i)
  i -= 1
end
s
