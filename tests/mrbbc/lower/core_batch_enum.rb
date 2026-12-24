# steps by keyword, enumerators of a String's lines, then and step without a block
r = []
1.step(by: 3, to: 8) { |x| r << x }
1.0.step(by: 0.5, to: 2.0) { |x| r << x }
1.0.step(2.0, 0.5) { |x| r << x }
1.step(by: 2) { |x| r << x; break if x > 6 }
e = 1.step(by: 2)
def msg
  yield
rescue ArgumentError, TypeError, IndexError => x
  x.message
end
[r, e.next, e.next, 1.step(by: 2).first(3), 1.step(nil, 3).take(2), 10.step(by: -3, to: 1).to_a,
 1.step(by: 2).lazy.map { |x| x * 2 }.first(3), msg { 1.step(by: 0) }, msg { 1.step(3, to: 4) },
 5.then.next, [1, 2].then.map { |a| a }, 5.then.with_index.to_a,
 "a\nb\n".each_line(chomp: true).to_a, "a,b".each_line(",").to_a, "a-b-".each_line("-", chomp: true).to_a,
 "a\n\n\nb".each_line("").to_a, (1..Float::INFINITY).lazy.map { |x| x * 2 }.first(3), [1].map!.size]
