# A blockless each_char, each_line, each_byte or times kept in a local is the Enumerator, whatever call follows: a block
# call on it does not turn the local into the Array the chained form (`s.each_char.map { }`) is lowered as, so next, peek
# and rewind run on it afterwards.
class StopIteration < IndexError
end

def ekb_end(e)
  e.next
rescue StopIteration => x
  [x.class, x.message]
end

s = "abc"
e = s.each_char
a = e.map { |c| c + "!" }
b = [e.next, e.peek, e.next, e.next, ekb_end(e), ekb_end(e)]
e.rewind
c = [e.next, e.to_a, e.first, e.with_index.to_a, e.class]
e2 = s.each_char
d = [e2.select { |ch| ch > "a" }, e2.next, e2.all? { |ch| ch > "a" }, e2.next]
e3 = "p\nq\n".each_line
f = [e3.map { |l| l.chomp }, e3.next, e3.next, ekb_end(e3)]
e4 = "hi".each_byte
g = [e4.map { |x| x + 1 }, e4.next, e4.peek, e4.next, ekb_end(e4)]
e5 = 3.times
h = [e5.map { |i| i * 2 }, e5.next, e5.next, e5.next, ekb_end(e5)]
r = [a, b, c, d, f, g, h, s.each_char.map { |ch| ch }, 2.times.map { |i| i }, "ab".each_byte.map { |x| x }]
r
