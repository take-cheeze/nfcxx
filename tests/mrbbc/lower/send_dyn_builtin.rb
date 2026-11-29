x = [1, 2, 3]
m = :size
[x.send(m), x.send(:length), x.send(:first)]
