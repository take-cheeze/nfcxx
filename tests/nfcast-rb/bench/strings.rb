# string building: interpolation, concatenation, sizes
s = +""
i = 0
n = 0
while i < 60_000
  t = "item#{i}-#{i * 3}"
  s << t << ","
  n += t.size
  s = +"" if s.size > 10_000
  i += 1
end
puts n, s.size
