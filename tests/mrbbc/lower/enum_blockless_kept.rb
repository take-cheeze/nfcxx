# a blockless times, each_byte, each_char or each_line whose Enumerator is kept (stored, passed on), not consumed by the next call
def firsts(e)
  [e.next, e.next]
end
t = 3.times
b = "ab".each_byte
c = "xy".each_char
l = "a\nb".each_line
r = [firsts(t), firsts(b), firsts(c), firsts(l)]
r << 4.times.reduce(0) { |s, i| s + i }
r << t.map { |i| i * 2 } << c.to_a << l.to_a
r
