a = [1, 2]
b = a.tap { |x| x.push(3) }
c = 1.tap { |x| x + 1 }
d = "s".tap { |x| x + "!" }
[a, b, c, d, a.equal?(b)]
