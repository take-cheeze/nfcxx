# byteindex and byterindex on characters of several bytes, deconstruct_keys of a Struct, and min_by(n) and max_by(n) without a block
require "set"
def show(l) = puts("#{l}: #{yield.inspect}")
rescue_it = ->(b) { b.call rescue "#{$!.class}: #{$!.message}" }
S = Struct.new(:a, :b); s = S.new(1, 2)
show(1) { [[1, 0], [-1], [5], ["a"], [:a, :z, :b], [:b]].map { |k| rescue_it.(-> { s.deconstruct_keys(k) }) } }
t = "héllo日l"
show(2) { [t.byterindex("l"), t.byterindex("l", 4), t.byterindex("l", -4), t.byterindex(/l/), t.byterindex(""), t.byteindex("l"), t.byteindex(/l/, 4), t.byterindex("z"), t.byteindex("日", -4), t.byteindex("l", 99), t.byterindex("l", 99), t.byteindex("l", -99), t.byterindex("l", -99)] }
show(3) { [rescue_it.(-> { t.byterindex("l", 2) }), rescue_it.(-> { t.byteindex("l", 2) })] }
show(4) { ["abcabc".byteindex("c", 3), "abcabc".byterindex("c", 3), "é日".b.byteindex("\xE6".b)] }
show(5) { [t.byteindex("", 10), t.byteindex("", 11), t.byterindex(/日/, 3), t.byterindex("é")] }
S2 = Set[3, 1, 2]
show(6) { [S2.max_by, S2.min_by(2), [1, 2].max_by(1), { a: 1 }.min_by(1), (1..3).max_by(2), (1..3).min_by] }
show(7) { [S2.min_by(2) { |x| x }, [3, 1, 2].max_by(2) { |x| x }, { a: 1, b: 2 }.max_by(1) { |k, v| v }, [3, 1].min_by.each { |x| -x }] }
show(8) { [S2.max_by(2).each { |x| -x }, { a: 1, b: 2 }.min_by(1).each { |k, v| -v }, (1..5).max_by(2).each { |x| x % 4 }] }
