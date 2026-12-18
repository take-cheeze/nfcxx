def t
  yield
rescue Exception => x
  "ERR #{x.class}: #{x.message[0, 60]}"
end

a = [1, 2, 3, 4, 5].to_enum(:each_slice, 2)
b = [1, 2, 3, 4].to_enum(:each_cons, 2)
c = [1, 2, 3].to_enum
d = [1, 2, 3].each_slice(2)
e = (1..4).to_enum(:each_slice, 3)
f = "abc".to_enum(:each_char)
[t { a.to_a }, t { a.next }, t { a.size }, t { b.to_a }, t { b.next }, t { b.size }, t { c.next }, t { c.size }, t { d.to_a },
 t { e.to_a }, t { f.to_a }, t { f.next }, t { c.map { |x| x * 2 } }, t { c.with_index(1).to_a }]
