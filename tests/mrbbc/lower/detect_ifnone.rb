called = 0
a = [1, 2, 3].detect(-> { called += 1; :miss }) { |x| x > 1 }
b = [1, 2, 3].detect(-> { called += 1; :miss }) { |x| x > 9 }
c = [nil, false].find(-> { called += 1; :miss }) { |x| x.nil? }
d = { a: 1, b: 2 }.find(-> { called += 1; :miss }) { |k, v| v == 9 }
e = [1, 2].detect(nil) { |x| x > 9 }
[a, b, c, d, e, called]
