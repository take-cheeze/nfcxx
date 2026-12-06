# select!, keep_if and filter! of an Array and a Hash with a block (mrbbc_core_more): nil from select! and filter! when
# nothing is removed, the receiver from keep_if; a break keeps the entries not visited yet
r = []
a = [1, 2, 3, 4, 5, 6]
r << a.select! { |x| x.even? } << a
b = [2, 4]
r << b.select! { |x| x.even? } << b
c = [1, 2, 3, 4]
r << c.keep_if { |x| x > 2 } << c
d = [1, 2]
r << d.keep_if { |x| x > 0 }.equal?(d)
e = [5, 6, 7]
r << e.filter! { |x| x != 6 } << e
f = [1, 2, 3, 4, 5]
r << f.select! { |x| break :stopped if x == 4; x.odd? } << f
h = { a: 1, b: 2, c: 3 }
r << h.select! { |k, v| v > 1 } << h
g = { a: 1 }
r << g.select! { |k, v| v > 0 } << g
i = { a: 1, b: 2, c: 3 }
r << i.keep_if { |k, v| k != :b } << i
j = { x: 1, y: 2 }
r << j.filter! { |k, v| v == 2 } << j
j[:z] = 3
r << j << j[:z] << j[:x]
k = %w[apple banana cherry]
r << k.select! { |w| w.include?("an") } << k.size
r
