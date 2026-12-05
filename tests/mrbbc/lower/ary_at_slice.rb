# Array#at, slice of an Array and a String, flatten! and compact!, !~ and Kernel#Array
a = [1, [2, [3, nil]], nil]
b = a.dup
c = [1, 2]
s = "hello"
r = []
r << a.at(0) << a.at(-1) << a.at(9) << a.at(1.7)
r << a.slice(1) << a.slice(0, 2) << a.slice(-2, 9) << a.slice(5, 1) << s.slice(1) << s.slice(1, 3) << s.slice(9)
r << b.flatten! << b << c.flatten! << c << a.compact! << a << c.compact! << [nil, nil].compact!
r << ("abc" !~ /b/) << ("abc" !~ /z/) << (nil !~ /a/) << (5 !~ 6) << $~.inspect
r << Array(nil) << Array([1, 2]) << Array(1..3) << Array({k: 1}) << Array("x") << Array(:s) << Array(2.5)
r
