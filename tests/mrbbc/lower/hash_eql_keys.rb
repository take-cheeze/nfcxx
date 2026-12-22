# Hashes as keys and set elements compare by content (Hash#eql?): the keys in any order, each value eql? (1 and 1.0 differ), so
# uniq, -, &, |, lookups and a Struct holding one treat equal Hashes as one.
Wrap = Struct.new(:h)
a = [{ name: 'g1', id: 1 }, { name: 'g2', id: 2 }, { id: 1, name: 'g1' }]
big = (1..40).map { |i| [i, i] }.to_h
result = [a.uniq.size, a[0] == a[2], a[0].eql?(a[2]), { a[0] => :x }[a[2]], (a - [a[0]]).size, (a & [a[2]]).size, (a | a).size,
          [{ a: 1 }, { a: 1.0 }].uniq.size, { a: 1 }.eql?({ a: 1.0 }), { a: 1 } == { a: 1.0 }, [{}, {}].uniq.size,
          [[{ a: [] }], [{ a: [] }]].uniq.size, [Wrap.new({ a: 1 }), Wrap.new({ a: 1 })].uniq.size,
          { big => 1 }[big.to_a.reverse.to_h], [{ a: { b: 1 } }, { a: { b: 1 } }].uniq.size]
result
